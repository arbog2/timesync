#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>   /* GetIpNetTable：取邻居表里的 MAC */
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
#include "lms_update.h"
#include "lms_script.h"
#include "lms_scrrun.h"
#include "lms_rich.h"
#include "util.h"

/* 发送记录里单个目标的状态（只在本文件内用，不进协议） */
#define LMS_TS_WAIT     0   /* 已发撤回帧，等学生回执 */
#define LMS_TS_DONE     1   /* 学生已确认撤回（或本来就没显示） */
#define LMS_TS_TIMEOUT  2   /* 重试用尽仍无回执 */
#define LMS_TS_ACKED    3   /* 学生早已点过确认，卡片已关 */
#define LMS_TS_OFFLINE  4   /* 撤回时不在线，不会补发 */
#define LMS_TS_LOST     5   /* 撤回帧已发但连接断了，等它重连再补一次 */

#define LMS_MSG_RECORDS        8                 /* 保留最近几条发送记录 */
#define LMS_RECALL_RETRY_MS    3000
#define LMS_RECALL_MAX_TRY     2

/* 一条富文本消息切出来的块。seq 是全局块号（rtf 的块在前，图片的块在后）。 */
typedef struct {
    unsigned char seg;        /* 0=rtf 1=img */
    unsigned char idx;        /* 图片序号 */
    int           off;        /* 在该段数据里的字节偏移 */
    int           len;        /* 本块长度 */
} lms_chunk_t;

#define LMS_MAX_CHUNKS   224   /* rtf 192KB/16KB=12 块 + 6 张图各 32 块 */

typedef struct {
    bool     used;
    unsigned id;
    unsigned session;
    bool     all;
    bool     need_ack;
    bool     sticky;         /* 常驻消息：不设撤回时限，学生端一直显示 */
    DWORD    sent_at;
    char     title[LMS_MAX_TITLE];
    char     body[LMS_MAX_BODY];
    int      state;          /* LMS_REC_* */

    /* 富文本载荷（深拷贝）。断线补发、撤回都要用到，释放时必须一起放。 */
    bool           rich;
    char*          rich_rtf;
    int            rich_rtf_len;
    int            rich_img_n;
    unsigned char* rich_img[LMS_MAX_MSG_IMG];
    int            rich_img_len[LMS_MAX_MSG_IMG];
    int            rich_img_w[LMS_MAX_MSG_IMG];
    int            rich_img_h[LMS_MAX_MSG_IMG];
    int            chunk_n;
    lms_chunk_t    chunks[LMS_MAX_CHUNKS];

    int      n;              /* 目标数 */
    char     ip[LMS_MAX_PEERS][46];        /* 发送时的目标快照 */
    unsigned char ts[LMS_MAX_PEERS];       /* LMS_TS_* */
    DWORD    retry_at[LMS_MAX_PEERS];
    int      try_n[LMS_MAX_PEERS];
} lms_msg_rec_t;

typedef struct {
    SOCKET s;
    bool   used;
    bool   online;
    bool   identified;
    bool   authed;          /* AUTH 应答验毕：可下发更新/配置/守护/关机重启等高危指令 */
    char   nonce1[33];      /* 学生端 HELLO 给的挑战随机数（hex） */
    char   nonce2[33];      /* 教师端 HELLO_OK 给的随机数（hex），验 AUTH 时拼接用 */
    bool   kick;            /* 请求网络线程关闭：UI 线程不直接 closesocket */

    char   ip[46];
    char   ips[256];
    char   caps[96];        /* HELLO 里的能力声明，如 "msgrecall,update" */
    char   host[64];
    char   user[64];
    char   cls[32];
    char   name[32];
    char   sid[32];
    char   build[32];       /* HELLO 上报的 exe 文件版本，更新匹配用 */
    char   arch[8];         /* HELLO 上报的进程架构 x64/x86 */
    char   mac[LMS_MAC_STR_LEN];   /* HELLO 上报的网卡 MAC；发 WoL、换 IP 认人用 */
    int    boot;            /* HELLO 上报的进程启动时刻（unix 秒），判重启用 */
    int    sysboot;         /* HELLO 上报的本次开机时刻（unix 秒），判整机重启用 */
    bool   in_roster;
    bool   checkin_sent;

    /* 批量更新：每台一份状态，教师端据此显示进度、决定发哪一块 */
    int    upd_state;       /* LMS_UPD_* */
    int    upd_pct;
    char   upd_info[96];
    char   upd_target[32];  /* 本次目标版本，重连后比对判"已生效" */
    unsigned upd_id;        /* 更新会话号，换包时递增 */
    int    upd_slot;        /* 用 s_upd.pkg 里的哪一个（按架构选的） */
    int    upd_seq;         /* 下一块要发的序号 */
    DWORD  upd_sent_at;     /* 当前块发出时刻，超时重发用 */
    int    upd_try;         /* 当前块已重发次数 */
    char   upd_reason[64];  /* 失败/跳过原因 */

    /* 批量执行脚本（传送/本地两种）：每台一份状态，与 upd_* 平行。
       scr_timeout_sec 是本次 EXEC 的超时（秒），tick 据此判"无回执超时"。 */
    int    scr_state;       /* LMS_SCR_* */
    int    scr_pct;
    char   scr_info[160];   /* 拼好的摘要，界面第 8 列直接显示 */
    unsigned scr_id;        /* 当前脚本会话号 */
    int    scr_seq;         /* 传送模式下一块序号 */
    DWORD  scr_sent_at;     /* 当前块/EXEC 发出时刻 */
    DWORD  scr_done_at;     /* 到终态的时刻，保留 5 分钟后清回 IDLE */
    int    scr_try;         /* 当前块重发次数 */
    int    scr_timeout_sec; /* 本次执行超时（秒） */
    int    scr_exit;        /* 学生端回执退出码，未执行为 -1 */

    /* 批量重启 / 关机：下发那一刻的进程启动时刻与开机时刻。
       两个都变了才算真重启——只比进程启动时刻，客户端崩溃被看门狗
       拉回来也会被当成重启成功；只比开机时刻，改系统时钟又会误判。
       关机复用这套字段，power_kind 区分是哪种动作。 */
    int    reboot_state;    /* LMS_RB_* */
    int    power_kind;      /* LMS_PWR_REBOOT / LMS_PWR_SHUTDOWN */
    int    reboot_boot;
    int    reboot_sysboot;
    DWORD  reboot_at;
    char   reboot_info[96];

    DWORD  last_rx;
    DWORD  conn_at;
    DWORD  last_ping;

    lms_buf_t in;
    lms_buf_t out;

    unsigned msg_id;
    unsigned msg_session;   /* msg_id 属于哪个教师端会话（见 lms_proto.h） */
    int      msg_state;
    /* 撤回跟踪与 msg_id 解耦：一台机器可能已经收到更新的一条消息，
       但旧消息的撤回回执还要认。 */
    unsigned revoke_id;
    unsigned revoke_session;
    DWORD    revoke_at;
    int      revoke_try;
    bool     revoke_wait;
    int      checkin;
    time_t   checkin_wall;

    /* 富文本分块发送状态（stop-and-wait）。rich_seq 是下一块要发的块号，
       学生端每收完一块回 ACK(seq+1) 才继续。 */
    bool     rich_active;
    unsigned rich_id;
    unsigned rich_session;
    int      rich_seq;
    int      rich_total;
    DWORD    rich_at;
    int      rich_try;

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

    /* 本次教师端进程的会话号。消息 id 只在一次进程内唯一（重启从 1 重来），
       学生端按 (session,id) 去重/撤回顾，否则重启后会误判旧消息。 */
    unsigned session;

    bool     msg_active;
    unsigned msg_id;
    char     msg_title[LMS_MAX_TITLE];
    char     msg_body[LMS_MAX_BODY];
    bool     msg_need_ack;
    unsigned msg_seq;

    /* 最近发送记录（环形）：撤回按钮作用于这里的一条。重启即清空，
       历史记录不落盘——撤回是课堂上的即时动作，隔天没有意义。 */
    lms_msg_rec_t msgs[LMS_MSG_RECORDS];
    int           msg_rec_next;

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
/* 富文本分块发送：实现放在文件后半部分，但 HELLO 补发和 tick 已经要用 */
static void rich_send_begin_locked(lms_peer_t* p, lms_msg_rec_t* r);
static void handle_rich_ack(lms_peer_t* p, const char* payload);
static void rich_tick_locked(void);

static lms_peer_info_t s_snap[LMS_MAX_PEERS];

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static void set_event(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = '\0';
    /* 截断会把 UTF-8 序列切一半，UI 那边 u2w 只能显示空白或方块。
       只在真的截断时（MSVC 的 _vsnprintf 返回 -1）回退到字符边界。 */
    if (n < 0) {
        size_t k = strlen(buf);
        while (k > 0 && ((unsigned char)buf[k - 1] & 0xC0) == 0x80) k--;
        if (k > 0 && (unsigned char)buf[k - 1] >= 0xC0) k--;
        buf[k] = '\0';
    }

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
            /* 不在这里 closesocket：网络线程可能正在 select/recv 这个句柄。
               标记后由它自己关，句柄不会被跨线程关掉或被复用。 */
            LOG_WARN("lms-teacher: tx buffer full for %s, kicking", p->ip);
            p->online = false;
            p->kick = true;
        } else if (p->out.len > 256 * 1024) {
            /* 对端明显不再消费：与其把整队列（含刚入队的帧）无声清空，
               不如踢线让学生端重连走补发路径（配置/守护/消息都有补发），
               且至少留一条日志知道发生过积压。此前是静默 clear。 */
            LOG_WARN("lms-teacher: tx queue over 256KB for %s, kicking", p->ip);
            p->online = false;
            p->kick = true;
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
    p->authed = false;
    p->nonce1[0] = p->nonce2[0] = '\0';
    p->kick = false;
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

/* 定义在下面的"发送记录/撤回"一节，HELLO 补发要用 */
static void resend_recalls_locked(lms_peer_t* p);
/* 断线期间的配置/守护补发：HELLO 时（未 authed 则跳过）与 AUTH 验毕时各调一次 */
static void resend_cfg_guard_locked(lms_peer_t* p);
/* 常驻消息的补发也走记录表 */
static lms_msg_rec_t* rec_last_pin_locked(void);
/* 最近一条普通消息（跳过常驻），断线补发用 */
static lms_msg_rec_t* rec_last_normal_locked(void);

/* 定义在下面的"批量更新"一节 */
static void handle_upd_ack(lms_peer_t* p, const char* payload);
static void handle_upd_result(lms_peer_t* p, const char* payload);
static void upd_tick_locked(void);

/* 定义在下面的"批量执行脚本"一节 */
static void handle_scr_ack(lms_peer_t* p, const char* payload);
static void handle_scr_result(lms_peer_t* p, const char* payload);
static void scr_tick_locked(void);

/* 定义在下面的"批量重启 / 关机"一节 */
static void handle_power_ack(lms_peer_t* p, const char* payload, int kind);
static void reboot_tick_locked(void);
/* 定义在下面的"远程唤醒"一节：下发关机/重启前用它把 MAC 补进 peer */
static void wol_fill_macs_locked(void);
/* 定义在"本机地址"一节：算广播地址要用它连子网前缀一起取回来 */
static bool local_ip_prefix(char* out, int cap, unsigned* prefix);

static void handle_hello(lms_peer_t* p, const char* payload) {
    char token[64] = "";
    lms_msg_get(payload, "token", token, sizeof(token));

    /* 挑战应答：新学生端在 HELLO 里带 nonce 并声明 hmac1 能力，此时不再走
       明文 token 比对——教师回 nonce2 与 tauth（HMAC 证明教师身份），学生
       再回 AUTH 证明自己（见 handle_auth）。验毕前 authed=false，高危指令
       一律不下发。老学生端（无 nonce）保持明文 token 兼容路径，但永远拿
       不到 authed，更新/关机/配置对其不可用，UI 侧显示“未授权”。 */
    char h_nonce1[33] = "";
    lms_msg_get(payload, "nonce", h_nonce1, sizeof(h_nonce1));
    char h_cap0[96] = "";
    lms_msg_get(payload, "cap", h_cap0, sizeof(h_cap0));
    bool use_hmac = t.cfg->link.token[0] && strlen(h_nonce1) == 32 &&
                    strstr(h_cap0, LMS_CAP_HMAC) != NULL;
    char tnonce_hex[33] = "", tauth_hex[65] = "";

    if (t.cfg->link.token[0] && !use_hmac && strcmp(token, t.cfg->link.token) != 0) {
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

    /* 身份字段先解析进栈变量，持锁后一次性发布：UI 线程会在锁内快照读这些
       字段，锁外逐字段写会让它读到新旧混合的 UTF-8（本文件其他路径均守此约）。 */
    char h_host[64] = "", h_user[64] = "", h_ips[256] = "", h_caps[96] = "",
         h_build[32] = "", h_arch[8] = "", h_mac[LMS_MAC_STR_LEN] = "";
    lms_msg_get(payload, "host", h_host, sizeof(h_host));
    lms_msg_get(payload, "user", h_user, sizeof(h_user));
    lms_msg_get(payload, "ips", h_ips, sizeof(h_ips));
    /* 能力声明（逗号分隔）。老学生端没有这个字段，撤回时按"可能不支持"处理。 */
    lms_msg_get(payload, "cap", h_caps, sizeof(h_caps));
    /* 文件版本与架构：更新包按这两项匹配。老学生端不带，留空即视为不支持更新。 */
    lms_msg_get(payload, "build", h_build, sizeof(h_build));
    lms_msg_get(payload, "arch", h_arch, sizeof(h_arch));
    /* 网卡 MAC：发 WoL 魔术包、以及 DHCP 换 IP 后认回同一台机器。
       老学生端没有这个字段，留空——那种机器的 MAC 只能靠 ARP 表补。 */
    lms_msg_get(payload, "mac", h_mac, sizeof(h_mac));
    /* 进程启动时刻 + 本次开机时刻（unix 秒）。老学生端不带，按 0 处理——
       没有它就没法区分"整机重启"和"只是断线重连/客户端被拉回"。 */
    int    h_boot     = lms_msg_get_int(payload, "boot", 0);
    int    h_sysboot  = lms_msg_get_int(payload, "sysboot", 0);
    int    h_offset   = lms_msg_get_int(payload, "offset", 0);
    if (!h_build[0]) util_utf8_copy(h_build, sizeof(h_build), "0.0.0.0");

    EnterCriticalSection(&t.cs);
    util_utf8_copy(p->nonce1, sizeof(p->nonce1), h_nonce1);
    p->authed = false;
    p->nonce2[0] = '\0';
    if (use_hmac) {
        /* 教师随机数 + 对学生的证明：tauth = HMAC(派生密钥, "T"+nonce1+nonce2)。
           派生与计算都在锁内：只读 t.cfg 的 token 一次短字符串。 */
        unsigned char rb[16];
        if (util_random_bytes(rb, sizeof(rb))) {
            lms_hex_encode(rb, (int)sizeof(rb), tnonce_hex);
            util_utf8_copy(p->nonce2, sizeof(p->nonce2), tnonce_hex);
            unsigned char key[32];
            if (lms_derive_key(t.cfg->link.token, LMS_AUTH_LABEL, key)) {
                char macdata[80];
                _snprintf(macdata, sizeof(macdata), "T%s%s", h_nonce1, tnonce_hex);
                macdata[sizeof(macdata) - 1] = '\0';
                lms_hmac_hex(key, macdata, tauth_hex, sizeof(tauth_hex));
            }
        }
        if (!tnonce_hex[0]) use_hmac = false;   /* 取随机失败：不发 tauth，按未授权连接处理 */
    }
    util_utf8_copy(p->host, sizeof(p->host), h_host);
    util_utf8_copy(p->user, sizeof(p->user), h_user);
    util_utf8_copy(p->ips, sizeof(p->ips), h_ips);
    util_utf8_copy(p->caps, sizeof(p->caps), h_caps);
    util_utf8_copy(p->build, sizeof(p->build), h_build);
    util_utf8_copy(p->arch, sizeof(p->arch), h_arch);
    util_utf8_copy(p->mac, sizeof(p->mac), h_mac);
    p->boot = h_boot;
    p->sysboot = h_sysboot;
    p->offset_ms = h_offset;
    p->identified = true;
    p->last_rx = GetTickCount();
    t.ver++;

    /* 同 IP、同机器名的另一条在线连接 = 这台机器重连后留下的旧连接。
       把旧连接上的签到/消息状态接过来再关掉它：断线重连不能把"已签到"弄丢。 */
    for (int k = 0; k < LMS_MAX_PEERS; k++) {
        lms_peer_t* o = &t.peers[k];
        if (o == p || !o->used || !o->online) continue;
        if (strcmp(o->ip, p->ip) != 0 || strcmp(o->host, p->host) != 0) continue;
        if (o->checkin != LMS_CK_NONE && p->checkin == LMS_CK_NONE) {
            p->checkin = o->checkin;
            p->checkin_wall = o->checkin_wall;
            p->checkin_sent = o->checkin_sent;
        }
        p->msg_state = o->msg_state;
        p->msg_id = o->msg_id;
        p->msg_session = o->msg_session;
        /* 撤回跟踪也要接过来：否则旧连接上"撤回已发、等回执"的状态会丢，
           重连后这台机器就一直停在"撤回中"。 */
        p->revoke_id = o->revoke_id;
        p->revoke_session = o->revoke_session;
        p->revoke_at = o->revoke_at;
        p->revoke_try = o->revoke_try;
        p->revoke_wait = o->revoke_wait;
        p->cfg_state = o->cfg_state;
        p->guard_state = o->guard_state;
        strncpy(p->cfg_info, o->cfg_info, sizeof(p->cfg_info) - 1);
        strncpy(p->guard_info, o->guard_info, sizeof(p->guard_info) - 1);
        /* 更新状态也要接过来：否则学生端重启（正是生效那一步）后，
           教师端会把它当成一台"没参与更新"的新机器，进度凭空消失。 */
        p->upd_state = o->upd_state;
        p->upd_pct = o->upd_pct;
        p->upd_id = o->upd_id;
        p->upd_sent_at = o->upd_sent_at;
        strncpy(p->upd_target, o->upd_target, sizeof(p->upd_target) - 1);
        strncpy(p->upd_info, o->upd_info, sizeof(p->upd_info) - 1);
        strncpy(p->upd_reason, o->upd_reason, sizeof(p->upd_reason) - 1);
        /* 重启状态同理：旧连接上"已下发/已回执"没等到判定的，要接到新连接上 */
        p->reboot_state = o->reboot_state;
        p->power_kind = o->power_kind;
        p->reboot_boot = o->reboot_boot;
        p->reboot_sysboot = o->reboot_sysboot;
        p->reboot_at = o->reboot_at;
        strncpy(p->reboot_info, o->reboot_info, sizeof(p->reboot_info) - 1);
        peer_close(o, "superseded by new connection");
        /* 旧槽位必须回收：只把 online 置 false 的话，名单匹配还会先命中它
           （slot 顺序在前），一台在线机器会一直显示成"离线"，直到重启教师端。 */
        o->used = false;
    }

    /* 同一 IP 的其他历史槽位（已掉线、机器名又对不上的）一并回收，
       否则同样会被名单匹配先命中。 */
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* o = &t.peers[i];
        if (o == p || !o->used || o->online) continue;
        if (strcmp(o->ip, p->ip) != 0) continue;
        o->used = false;
        LOG_INFO("lms-teacher: released stale slot for %s (host=%s)",
                 o->ip, o->host[0] ? o->host : "-");
        t.ver++;
    }

    /* 同一台机器换了 IP（DHCP 重租）或刚从关机状态回来：
       旧槽位是离线的，上面那条"同 IP 同机器名"接不到它，只能靠 MAC 认人。
       把重启/唤醒/更新/签到记录搬过来再回收槽位，否则唤醒回来的机器会被
       当成一台全新机器，状态列永远停在"唤醒后没上线"，名单也对不上。 */
    if (p->mac[0]) {
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_peer_t* o = &t.peers[i];
            if (o == p || !o->used || o->online) continue;
            if (!o->mac[0] || strcmp(o->mac, p->mac) != 0) continue;
            if (strcmp(o->ip, p->ip) == 0) continue;   /* 同 IP 已在上面接走 */

            if (o->checkin != LMS_CK_NONE && p->checkin == LMS_CK_NONE) {
                p->checkin = o->checkin;
                p->checkin_wall = o->checkin_wall;
                p->checkin_sent = o->checkin_sent;
            }
            p->upd_state = o->upd_state;
            p->upd_pct = o->upd_pct;
            p->upd_id = o->upd_id;
            p->upd_sent_at = o->upd_sent_at;
            strncpy(p->upd_target, o->upd_target, sizeof(p->upd_target) - 1);
            strncpy(p->upd_info, o->upd_info, sizeof(p->upd_info) - 1);
            strncpy(p->upd_reason, o->upd_reason, sizeof(p->upd_reason) - 1);
            p->reboot_state = o->reboot_state;
            p->power_kind = o->power_kind;
            p->reboot_boot = o->reboot_boot;
            p->reboot_sysboot = o->reboot_sysboot;
            p->reboot_at = o->reboot_at;
            strncpy(p->reboot_info, o->reboot_info, sizeof(p->reboot_info) - 1);

            /* 接线：新连接的 IP 变了，设备表/名单都按 IP 存的，通知 UI 换行 */
            LOG_INFO("lms-teacher: adopted %s by mac %s (was %s)",
                     p->ip, p->mac, o->ip);
            o->used = false;
            t.ver++;
        }
    }

    /* 整机重启判据：进程启动时刻和本次开机时刻都要变。
       只变一个（客户端崩溃被拉回、系统时钟被校）都不算重启成功。
       关机不适用：机器已经关掉，不会带着新 boot 回来。 */
    if (p->power_kind == LMS_PWR_REBOOT &&
        (p->reboot_state == LMS_RB_SENT || p->reboot_state == LMS_RB_ACKED)) {
        bool proc_changed = (p->reboot_boot > 0 && p->boot > 0 &&
                             p->boot != p->reboot_boot);
        bool os_changed = true;
        if (p->reboot_sysboot > 0 && p->sysboot > 0)
            os_changed = (p->sysboot != p->reboot_sysboot);

        if (proc_changed && os_changed) {
            /* 带上确认时刻：老师能一眼看出这是刚才那次，不是上一轮的旧结果 */
            SYSTEMTIME lt;
            GetLocalTime(&lt);
            char info[96];
            _snprintf(info, sizeof(info), "已重启 %02d:%02d:%02d",
                      (int)lt.wHour, (int)lt.wMinute, (int)lt.wSecond);
            info[sizeof(info) - 1] = '\0';

            p->reboot_state = LMS_RB_DONE;
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), info);
            LOG_INFO("reboot: %s back, proc %d->%d, sys %d->%d",
                     p->ip, p->reboot_boot, p->boot, p->reboot_sysboot, p->sysboot);
            t.ver++;
        }
    }

    /* 唤醒判据：魔术包没有回执，机器能自己连上来就是成功。
       这里不用比 boot——目标本来就在关机状态，能发 HELLO 说明已经开过机了。 */
    if (p->power_kind == LMS_PWR_WOL && p->reboot_state == LMS_RB_SENT) {
        SYSTEMTIME lt;
        GetLocalTime(&lt);
        char info[96];
        _snprintf(info, sizeof(info), "已唤醒 %02d:%02d:%02d",
                  (int)lt.wHour, (int)lt.wMinute, (int)lt.wSecond);
        info[sizeof(info) - 1] = '\0';

        p->reboot_state = LMS_RB_DONE;
        p->reboot_at = GetTickCount();
        util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), info);
        LOG_INFO("wol: %s is back", p->ip);
        t.ver++;
    }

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

    /* 生效判据：重启回来的 build 等于目标版本。
       学生端在重启前来不及发 UPD_RESULT(applied) 是常态，靠这条兜住。 */
    if (p->upd_state == LMS_UPD_APPLYING && p->upd_target[0] &&
        util_vercmp(p->build, p->upd_target) == 0) {
        p->upd_state = LMS_UPD_DONE;
        p->upd_pct = 100;
        _snprintf(p->upd_info, sizeof(p->upd_info), "已生效 %s", p->build);
        p->upd_info[sizeof(p->upd_info) - 1] = '\0';
        LOG_INFO("lms-teacher: %s updated to %s", p->ip, p->build);
    }
    LeaveCriticalSection(&t.cs);

    lms_msg_t ok;
    lms_msg_init(&ok, LMS_T_HELLO_OK);
    lms_msg_add(&ok, "tver", LMS_VER);
    lms_msg_add_int(&ok, "time", (long long)time(NULL));
    if (use_hmac && tnonce_hex[0]) {
        lms_msg_add(&ok, "tnonce", tnonce_hex);
        lms_msg_add(&ok, "tauth", tauth_hex);
    }
    peer_enqueue(p, ok.b.p, ok.b.len);
    lms_msg_free(&ok);

    LOG_INFO("lms-teacher: %s online host=%s user=%s roster=%s build=%s caps=%s",
             p->ip, p->host, p->user, p->in_roster ? p->name : "-",
             p->build[0] ? p->build : "?", p->caps);
    t.ver++;

    /* 以下补发都要读 t.msg_active / 发送记录，必须持锁：
       否则会和"刚发出的撤回"擦肩而过——撤回清了标记，补发还按旧值把
       已经撤回的消息又推回给这台刚重连的机器。 */
    EnterCriticalSection(&t.cs);

    /* 断线期间没看到的消息补发：以发送记录为准。
       比原来只看 msg_active 多两种情况：
         · 「发给选中」的消息也能补（目标记在记录里）；
         · 已经确认过的不再弹第二次。
       消息没有时效：只要老师没撤回，就一直补。 */
    {
        lms_msg_rec_t* r = rec_last_normal_locked();
        if (r && r->state == LMS_REC_LIVE) {
            bool target = r->all;
            int tk = -1;
            for (int k = 0; k < r->n; k++) {
                if (strcmp(r->ip[k], p->ip) == 0) { target = true; tk = k; break; }
            }

            bool confirmed = (p->msg_id == r->id &&
                              p->msg_session == r->session &&
                              p->msg_state == LMS_MS_CONFIRMED);

            if (target && !confirmed && !(tk >= 0 && r->ts[tk] == LMS_TS_DONE)) {
                if (r->rich && strstr(p->caps, LMS_CAP_RICHMSG)) {
                    /* 富文本消息断线补发：重新发 BEGIN，学生端会从头要块 */
                    rich_send_begin_locked(p, r);
                } else {
                    lms_msg_t m;
                    lms_msg_init(&m, LMS_T_MSG);
                    lms_msg_add_int(&m, "id", r->id);
                    lms_msg_add_int(&m, "s", r->session);
                    lms_msg_add_int(&m, "need_ack", r->need_ack ? 1 : 0);
                    lms_msg_add(&m, "title", r->title);
                    lms_msg_add(&m, "body", r->body);
                    peer_enqueue(p, m.b.p, m.b.len);
                    lms_msg_free(&m);
                }

                p->msg_id = r->id;
                p->msg_session = r->session;
                p->msg_state = LMS_MS_SENT;
                LOG_INFO("lms-teacher: resend msg %u/%u to %s (was offline)",
                         r->session, r->id, p->ip);
            }
        }
    }
    /* 常驻消息：断线期间它一直有效，重连就补一次。
       用记录表定位而不是 msg_active——后者只跟普通消息走。 */
    {
        lms_msg_rec_t* pin = rec_last_pin_locked();
        if (pin && pin->state == LMS_REC_LIVE) {
            bool mine = false;
            for (int k = 0; k < pin->n; k++)
                if (strcmp(pin->ip[k], p->ip) == 0) { mine = true; break; }
            if (mine) {
                lms_msg_t pm;
                lms_msg_init(&pm, LMS_T_MSG_PIN);
                lms_msg_add_int(&pm, "id", pin->id);
                lms_msg_add_int(&pm, "s", pin->session);
                lms_msg_add(&pm, "title", pin->title);
                lms_msg_add(&pm, "body", pin->body);
                peer_enqueue(p, pm.b.p, pm.b.len);
                lms_msg_free(&pm);
            }
        }
    }

    /* 断线期间有撤回没送到的：补一次 CLEAR，别让旧卡片一直挂着 */
    resend_recalls_locked(p);
    /* 断线期间下发的配置/守护补发：未 authed 时跳过，AUTH 验毕后还会补一次 */
    resend_cfg_guard_locked(p);
    /* 签到进行中重连：直接重新锁屏 */
    if (t.attend_active && p->in_roster && strcmp(p->cls, t.attend_cls) == 0 &&
        p->checkin == LMS_CK_NONE) {
        send_checkin_start(p);
    }

    LeaveCriticalSection(&t.cs);
}

/* ------------------------------------------------------------------ */
/* 发送记录 / 撤回                                                     */
/* ------------------------------------------------------------------ */

/* 以下 rec_* 都要求调用方已持有 t.cs。 */

/* 释放记录里的富文本载荷。记录被复用、撤回完成或程序退出时都要调，
   否则图片的堆内存会一直挂着。 */
static void rec_free_rich(lms_msg_rec_t* r) {
    if (!r) return;
    if (r->rich_rtf) { free(r->rich_rtf); r->rich_rtf = NULL; }
    for (int i = 0; i < LMS_MAX_MSG_IMG; i++) {
        if (r->rich_img[i]) { free(r->rich_img[i]); r->rich_img[i] = NULL; }
        r->rich_img_len[i] = 0;
    }
    r->rich_rtf_len = 0;
    r->rich_img_n = 0;
    r->chunk_n = 0;
    r->rich = false;
}

static lms_msg_rec_t* rec_find_locked(unsigned id, unsigned sess) {
    if (!id) return NULL;
    /* sess 为 0 表示老学生端没带会话号：按当前会话查即可 */
    unsigned want = sess ? sess : t.session;
    for (int i = 0; i < LMS_MSG_RECORDS; i++) {
        lms_msg_rec_t* r = &t.msgs[i];
        if (r->used && r->id == id && r->session == want) return r;
    }
    return NULL;
}

static lms_msg_rec_t* rec_last_locked(void) {
    for (int k = 1; k <= LMS_MSG_RECORDS; k++) {
        int i = ((t.msg_rec_next - k) % LMS_MSG_RECORDS + LMS_MSG_RECORDS) % LMS_MSG_RECORDS;
        if (t.msgs[i].used) return &t.msgs[i];
    }
    return NULL;
}

/* 最近一条常驻消息。常驻消息可能不是"最后一条"——中间发过普通消息也算。
   撤回常驻、断线补发都靠它定位。 */
static lms_msg_rec_t* rec_last_pin_locked(void) {
    for (int k = 1; k <= LMS_MSG_RECORDS; k++) {
        int i = ((t.msg_rec_next - k) % LMS_MSG_RECORDS + LMS_MSG_RECORDS) % LMS_MSG_RECORDS;
        if (t.msgs[i].used && t.msgs[i].sticky) return &t.msgs[i];
    }
    return NULL;
}

/* 最近一条普通消息（跳过常驻）。学生重连时按它补发。 */
static lms_msg_rec_t* rec_last_normal_locked(void) {
    for (int k = 1; k <= LMS_MSG_RECORDS; k++) {
        int i = ((t.msg_rec_next - k) % LMS_MSG_RECORDS + LMS_MSG_RECORDS) % LMS_MSG_RECORDS;
        if (t.msgs[i].used && !t.msgs[i].sticky) return &t.msgs[i];
    }
    return NULL;
}

static lms_msg_rec_t* rec_new_locked(unsigned id, bool all, bool need_ack,
                                     bool sticky, const char* title, const char* body) {
    lms_msg_rec_t* r = &t.msgs[t.msg_rec_next % LMS_MSG_RECORDS];
    t.msg_rec_next++;
    rec_free_rich(r);              /* 槽位复用前先把上一条的图片释放掉 */
    memset(r, 0, sizeof(*r));
    r->used      = true;
    r->id        = id;
    r->session   = t.session;
    r->all       = all;
    r->need_ack  = need_ack;
    r->sticky    = sticky;
    r->sent_at   = GetTickCount();
    r->state     = LMS_REC_LIVE;
    strncpy(r->title, title ? title : "", sizeof(r->title) - 1);
    strncpy(r->body,  body  ? body  : "", sizeof(r->body)  - 1);
    return r;
}

static void rec_add_target(lms_msg_rec_t* r, const char* ip) {
    if (!r || !ip || !ip[0] || r->n >= LMS_MAX_PEERS) return;
    for (int i = 0; i < r->n; i++)
        if (strcmp(r->ip[i], ip) == 0) return;
    strncpy(r->ip[r->n], ip, sizeof(r->ip[0]) - 1);
    r->ts[r->n] = LMS_TS_WAIT;   /* 已下发，等回执/确认 */
    r->n++;
}

/* 按目标的撤回跟踪状态汇总记录状态。 */
static void rec_refresh_locked(lms_msg_rec_t* r) {
    if (!r || !r->used) return;
    int wait = 0;
    for (int k = 0; k < r->n; k++)
        if (r->ts[k] == LMS_TS_WAIT) wait++;
    if (r->state == LMS_REC_REVOKING && wait == 0)
        r->state = LMS_REC_REVOKED;
}

static void rec_mark_locked(lms_msg_rec_t* r, const char* ip, int st) {
    if (!r || !ip) return;
    for (int k = 0; k < r->n; k++) {
        if (strcmp(r->ip[k], ip) == 0) { r->ts[k] = (unsigned char)st; break; }
    }
    rec_refresh_locked(r);
}

/* 按 IP 找当前在线的那条连接（同 IP 可能残留一条被顶掉的旧连接）。 */
static lms_peer_t* peer_by_ip_locked(const char* ip) {
    lms_peer_t* hit = NULL;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (p->used && p->online && strcmp(p->ip, ip) == 0) hit = p;
    }
    return hit;
}

static void send_clear_to(lms_peer_t* p, unsigned id, unsigned sess) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG_CLEAR);
    lms_msg_add_int(&m, "id", (long long)id);
    if (sess) lms_msg_add_int(&m, "s", (long long)sess);
    lms_msg_add(&m, "why", "recall");
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
}

/* 断线期间下发的配置/守护补发。必须已授权（authed）才发：CFG/GUARD 会改
   学生机配置与进程名单；HELLO 时新客户端还没回 AUTH，所以这里跳过，
   AUTH 验毕（handle_auth）再调一次。老学生端无此能力，补发同样被挡。 */
static void resend_cfg_guard_locked(lms_peer_t* p) {
    if (!p || !p->authed) return;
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
    t.ver++;
}

/* AUTH 应答验证（dispatch 已持锁调用）：sauth 应为
   HMAC(派生密钥, "S"+nonce1+nonce2) 的 hex。验毕置 authed 并补发配置/守护。
   失败不踢线（与老客户端兼容），只是停在未授权状态、高危指令不可用。 */
static void handle_auth(lms_peer_t* p, const char* payload) {
    if (p->authed) return;
    if (!t.cfg->link.token[0] || !p->nonce1[0] || !p->nonce2[0]) return;
    char sauth[65] = "";
    lms_msg_get(payload, "sauth", sauth, sizeof(sauth));
    if (strlen(sauth) != 64) {
        LOG_WARN("lms-teacher: %s AUTH malformed, remain unauthorized", p->ip);
        return;
    }
    unsigned char key[32];
    char expect[65] = "";
    char macdata[80];
    if (!lms_derive_key(t.cfg->link.token, LMS_AUTH_LABEL, key)) return;
    _snprintf(macdata, sizeof(macdata), "S%s%s", p->nonce1, p->nonce2);
    macdata[sizeof(macdata) - 1] = '\0';
    if (!lms_hmac_hex(key, macdata, expect, sizeof(expect))) return;
    /* 定长比较，恒定时间巡行（64 字符），避免逐字短路的计时侧信道（纵深，
       明文 token 兼容路径下意义有限，但新路径不留这个口子）。 */
    unsigned diff = 0;
    for (int i = 0; i < 64; i++) diff |= (unsigned)(unsigned char)(expect[i] ^ sauth[i]);
    if (diff != 0) {
        LOG_WARN("lms-teacher: %s AUTH verify failed, remain unauthorized", p->ip);
        return;
    }
    p->authed = true;
    LOG_INFO("lms-teacher: %s authenticated (hmac1)", p->ip);
    t.ver++;
    resend_cfg_guard_locked(p);
}

/* 重连补发：这台机器有"撤回帧发出去时正好断线"的记录（LOST），
   重连后补一次 CLEAR。总尝试次数翻倍封顶后不再纠缠，标 TIMEOUT。 */
static void resend_recalls_locked(lms_peer_t* p) {
    if (!p) return;
    for (int i = 0; i < LMS_MSG_RECORDS; i++) {
        lms_msg_rec_t* r = &t.msgs[i];
        if (!r->used) continue;
        for (int k = 0; k < r->n; k++) {
            if (strcmp(r->ip[k], p->ip) != 0) continue;
            if (r->ts[k] != LMS_TS_LOST) continue;
            if (r->try_n[k] >= LMS_RECALL_MAX_TRY * 2) {
                r->ts[k] = LMS_TS_TIMEOUT;
                continue;
            }
            send_clear_to(p, r->id, r->session);
            r->ts[k] = LMS_TS_WAIT;
            r->retry_at[k] = GetTickCount();
            r->try_n[k]++;
            r->state = LMS_REC_REVOKING;
            p->revoke_id = r->id;
            p->revoke_session = r->session;
            p->revoke_at = GetTickCount();
            p->revoke_try = r->try_n[k];
            p->revoke_wait = true;
            LOG_INFO("lms-teacher: resend recall %u/%u to %s",
                     r->session, r->id, p->ip);
        }
    }
}

/* 撤回的超时/重试，由网络线程每 200ms 调一次（持锁）。 */
static void recall_tick_locked(void) {
    DWORD now = GetTickCount();
    bool changed = false;

    for (int i = 0; i < LMS_MSG_RECORDS; i++) {
        lms_msg_rec_t* r = &t.msgs[i];
        if (!r->used || r->state != LMS_REC_REVOKING) continue;

        for (int k = 0; k < r->n; k++) {
            if (r->ts[k] != LMS_TS_WAIT) continue;
            if (now - r->retry_at[k] < LMS_RECALL_RETRY_MS) continue;

            lms_peer_t* p = peer_by_ip_locked(r->ip[k]);
            if (!p) {
                /* 撤回帧发出后连接断了：不在这里死等。标记 LOST，
                   学生重连时由 handle_hello 补发一次 CLEAR。 */
                r->ts[k] = LMS_TS_LOST;
                changed = true;
                continue;
            }
            if (r->try_n[k] >= LMS_RECALL_MAX_TRY) {
                r->ts[k] = LMS_TS_TIMEOUT;
                if (p->revoke_wait && p->revoke_id == r->id) {
                    p->revoke_wait = false;
                    if (p->msg_id == r->id && p->msg_state == LMS_MS_REVOKE_PENDING)
                        p->msg_state = LMS_MS_REVOKE_TIMEOUT;
                }
                changed = true;
                continue;
            }
            send_clear_to(p, r->id, r->session);
            r->try_n[k]++;
            r->retry_at[k] = now;
            changed = true;
        }
        int before = r->state;
        rec_refresh_locked(r);
        if (r->state != before) changed = true;
    }
    if (changed) t.ver++;
}

static void handle_msg_ack(lms_peer_t* p, const char* payload) {
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    unsigned sess = (unsigned)lms_msg_get_int(payload, "s", 0);
    char state[32] = "";
    lms_msg_get(payload, "state", state, sizeof(state));
    if (id == 0) return;

    /* 撤回回执可能晚于"更新的一条消息"到达：这时 p->msg_id 已经不是它，
       但记录还要更新，否则界面会一直显示"撤回中"。 */
    const bool is_current = (id == p->msg_id);
    const bool is_recall  = p->revoke_wait && id == p->revoke_id;
    if (!is_current && !is_recall) return;

    /* 会话号对不上说明是上一轮教师端进程的同 id 消息，直接忽略。
       学生端不带 s 时（老版本）退化回只比 id。 */
    if (sess && p->msg_session && sess != p->msg_session) {
        if (!(is_recall && sess == p->revoke_session)) return;
    }

    if (strcmp(state, "confirmed") == 0) {
        if (!is_current) return;   /* 旧消息的确认不回写当前这条的状态 */
        /* 已经撤回过的不降级成"已确认"：卡片是关掉的，但教师端要知道
           这次撤回没能拦住学生看到（UI 上提示"该机已确认"）。 */
        if (p->msg_state == LMS_MS_REVOKED ||
            p->msg_state == LMS_MS_REVOKE_PENDING ||
            p->msg_state == LMS_MS_REVOKE_TIMEOUT) return;
        p->msg_state = LMS_MS_CONFIRMED;
        t.ver++;
    } else if (strcmp(state, "revoked") == 0) {
        /* 已经点过确认的不降级：卡片本来就已经关了，但教师在界面上要看到
           "这台学生已经确认过，撤回没拦住他看到"。 */
        if (is_current && p->msg_state != LMS_MS_CONFIRMED)
            p->msg_state = LMS_MS_REVOKED;
        p->revoke_wait = false;
        EnterCriticalSection(&t.cs);
        lms_msg_rec_t* r = rec_find_locked(id, sess);
        if (r) rec_mark_locked(r, p->ip, LMS_TS_DONE);
        t.ver++;
        LeaveCriticalSection(&t.cs);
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

    if (strcmp(type, LMS_T_AUTH) == 0) { handle_auth(p, payload); return; }

    p->last_rx = GetTickCount();

    if (strcmp(type, LMS_T_PONG) == 0) {
        p->offset_ms = lms_msg_get_int(payload, "offset", (int)p->offset_ms);
        return;
    }
    if (strcmp(type, LMS_T_MSG_ACK) == 0) { handle_msg_ack(p, payload); return; }
    if (strcmp(type, LMS_T_MSG_RICH_ACK) == 0) { handle_rich_ack(p, payload); return; }
    if (strcmp(type, LMS_T_CFG_ACK) == 0) { handle_cfg_ack(p, payload, false); return; }
    if (strcmp(type, LMS_T_GUARD_ACK) == 0) { handle_cfg_ack(p, payload, true); return; }
    if (strcmp(type, LMS_T_UPD_ACK) == 0)    { handle_upd_ack(p, payload); return; }
    if (strcmp(type, LMS_T_UPD_RESULT) == 0) { handle_upd_result(p, payload); return; }
    if (strcmp(type, LMS_T_SCRIPT_ACK) == 0)    { handle_scr_ack(p, payload); return; }
    if (strcmp(type, LMS_T_SCRIPT_RESULT) == 0) { handle_scr_result(p, payload); return; }
    if (strcmp(type, LMS_T_REBOOT_OS_ACK) == 0) { handle_power_ack(p, payload, LMS_PWR_REBOOT); return; }
    if (strcmp(type, LMS_T_SHUTDOWN_OS_ACK) == 0) { handle_power_ack(p, payload, LMS_PWR_SHUTDOWN); return; }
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
        if (!t.peers[i].used || strcmp(t.peers[i].ip, ip) != 0) continue;
        /* 同一个源 IP 有两种可能：同一台机器重连（旧连接已死），或者 NAT 后面
           的另一台机器。只要旧连接还没到"判离线"的时限就不动它——学生端心跳是
           5~10 秒一次，用 3 秒当分界会把一台正常在线的机器顶掉。
           真死了的连接由 30 秒超时清理；同机重连则由 HELLO 按机器名合并（见 handle_hello）。 */
        if (!t.peers[i].online || GetTickCount() - t.peers[i].last_rx > LMS_OFFLINE_MS) {
            peer_close(&t.peers[i], "reconnect");
            p = &t.peers[i];
        }
        break;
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
    int oldReboot = p->reboot_state, oldRebootBoot = p->reboot_boot;
    int oldPowerKind = p->power_kind;
    int oldRebootSys = p->reboot_sysboot;
    DWORD oldRebootAt = p->reboot_at;
    char oldRebootInfo[96];
    strncpy(oldRebootInfo, p->reboot_info, sizeof(oldRebootInfo) - 1);
    oldRebootInfo[sizeof(oldRebootInfo) - 1] = '\0';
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
    /* 重启状态必须跟着人走：学生退线重连正好是判"重启完成"的时机，
       状态被 memset 掉就永远判不出来。 */
    p->reboot_state = sameIp ? oldReboot : LMS_RB_IDLE;
    p->power_kind = sameIp ? oldPowerKind : LMS_PWR_REBOOT;
    p->reboot_boot = sameIp ? oldRebootBoot : 0;
    p->reboot_sysboot = sameIp ? oldRebootSys : 0;
    p->reboot_at = sameIp ? oldRebootAt : 0;
    strncpy(p->reboot_info, sameIp ? oldRebootInfo : "", sizeof(p->reboot_info) - 1);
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
        /* inet_ntoa 非线程安全（静态缓冲）：此处唯一调用点是网络线程且结果
           立刻拷进 ip，当前安全。x86 工具链下 inet_ntop 不可直接链接
           （头文件/库版本差异），故保留 inet_ntoa；禁止把这行挪到多线程或
           延迟读取返回值。 */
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
        if (!p->online) break;          /* 上一帧处理中被关闭（如密钥错误） */
        /* 收到的东西会改 peer 身份、签到状态、名单导出，UI 线程同时在读这些。
           临界区可重入，dispatch 里各处 peer_enqueue 再进锁也不会死锁。 */
        EnterCriticalSection(&t.cs);
        dispatch(p, payload);
        LeaveCriticalSection(&t.cs);
    }
}

/* ------------------------------------------------------------------ */
/* 线程                                                                */
/* ------------------------------------------------------------------ */

static void run_netsh(const WCHAR* fmt, ...) {
    WCHAR netsh[MAX_PATH] = L"";
    util_build_sys_bin_path(L"netsh.exe", netsh, MAX_PATH);

    WCHAR body[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(body, 512, fmt, ap);
    va_end(ap);
    body[511] = L'\0';

    WCHAR args[MAX_PATH + 640];
    _snwprintf(args, (int)(sizeof(args) / sizeof(args[0])), L"\"%s\" %s", netsh, body);
    args[(int)(sizeof(args) / sizeof(args[0])) - 1] = L'\0';

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, args, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        return;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 5000);
    if (w == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static void ensure_firewall(int port) {
    if (!util_is_elevated()) {
        LOG_INFO("lms-teacher: not elevated, skip firewall rule (Windows may prompt)");
        return;
    }
    /* 先删再加：同名规则每启动一次就多一条，时间长了防火墙里全是重复项。 */
    run_netsh(L"advfirewall firewall delete rule name=\"LANClassroom\"");
    run_netsh(L"advfirewall firewall add rule name=\"LANClassroom\" "
              L"dir=in action=allow protocol=TCP localport=%d profile=any enable=yes",
              port);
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
    /* backlog 128：开机全班同时重连时 32 易溢出（靠 TCP 重传恢复、慢）。
       监听队列只占内核资源，无副作用。 */
    if (listen(t.ls, 128) == SOCKET_ERROR) {
        LOG_ERROR("lms-teacher: listen failed err=%d", WSAGetLastError());
        closesocket(t.ls);
        t.ls = INVALID_SOCKET;
        return 0;
    }
    lms_set_nonblock(t.ls);
    ensure_firewall(t.port);

    LOG_INFO("lms-teacher: listening on 0.0.0.0:%d", t.port);
    set_event("已监听 %d 端口，等待学生上线", t.port);
    if (!t.cfg->link.token[0]) {
        LOG_WARN("lms-teacher: no shared token set; anyone on this network can "
                 "connect as a student or impersonate the teacher");
        set_event("提示：未设置共享密钥，同网段任何人都能接入，建议在本机设置里配置");
    }

    while (InterlockedCompareExchange(&t.stop, 0, 0) == 0) {
        EnterCriticalSection(&t.cs);
        fd_set rf;
        FD_ZERO(&rf);
        /* FD_SET 只接受值 < FD_SETSIZE 的 socket；Windows 的 SOCKET 值不保证
           小于它，进程句柄很多时 FD_SET 会写穿 fd_set。监听 socket 越界只能
           记错放弃本轮（不该发生，句柄在启动初期分配）。 */
        if (t.ls == INVALID_SOCKET || t.ls >= FD_SETSIZE) {
            LOG_ERROR("lms-teacher: listen socket %llu >= FD_SETSIZE %d, cannot select",
                      (unsigned long long)t.ls, FD_SETSIZE);
            LeaveCriticalSection(&t.cs);
            Sleep(500);
            continue;
        }
        FD_SET(t.ls, &rf);
        SOCKET maxfd = t.ls;
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            if (t.peers[i].used && t.peers[i].online && t.peers[i].s != INVALID_SOCKET) {
                if (t.peers[i].s >= FD_SETSIZE) {
                    LOG_WARN("lms-teacher: peer socket too large (%llu), kicking %s",
                             (unsigned long long)t.peers[i].s, t.peers[i].ip);
                    peer_close(&t.peers[i], "socket >= FD_SETSIZE");
                    continue;
                }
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

            if (p->kick) { peer_close(p, "kicked"); continue; }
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

        /* 撤回的重试/超时：每 200ms 一轮，3 秒没回执重发一次，两次为限 */
        recall_tick_locked();
        rich_tick_locked();
        upd_tick_locked();
        scr_tick_locked();
        reboot_tick_locked();

        /* 签到超时自动结束，避免教师端崩了学生被永久锁住 */
        if (t.attend_active &&
            (int)((now - t.attend_start) / 1000) > t.attend_deadline) {
            t.attend_active = false;
            t.attend_finished = true;
            for (int i = 0; i < LMS_MAX_PEERS; i++) {
                lms_peer_t* p = &t.peers[i];
                if (!p->used) continue;
                bool mine = p->in_roster && strcmp(p->cls, t.attend_cls) == 0;
                if (!mine && !p->checkin_sent) continue;
                if (p->checkin == LMS_CK_NONE) p->checkin = LMS_CK_ABSENT;
                if (p->online && p->checkin_sent) {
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

/* 当前上课班级存到 %ProgramData%\LANTimeSync\teacher.state。
   不进 teacher.ini：那是随 exe 走的部署配置，而"现在哪个班在上课"是运行状态。 */
static void state_path(char* out, int cap) {
    char prog[MAX_PATH] = "";
    GetEnvironmentVariableA("ProgramData", prog, sizeof(prog));
    _snprintf(out, cap, "%s\\LANTimeSync\\teacher.state", prog);
    out[cap - 1] = '\0';
}

static void save_cur_class(void) {
    char path[MAX_PATH];
    state_path(path, sizeof(path));
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "cur_class=%s\n", t.cur_cls);
    fclose(f);
}

static void load_cur_class(void) {
    char path[MAX_PATH];
    state_path(path, sizeof(path));
    FILE* f = fopen(path, "r");
    t.cur_cls[0] = '\0';
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "cur_class=", 10) == 0) {
                strncpy(t.cur_cls, line + 10, sizeof(t.cur_cls) - 1);
                t.cur_cls[sizeof(t.cur_cls) - 1] = '\0';
                char* nl = strpbrk(t.cur_cls, "\r\n");
                if (nl) *nl = '\0';
            }
        }
        fclose(f);
    }
    /* 名单里已经没有这个班（换过名单）就当没指定，不能卡在一个空班上 */
    if (t.cur_cls[0]) {
        char classes[128][32];
        int n = lms_roster_classes(t.roster, t.roster_n, classes, 128);
        bool found = false;
        for (int i = 0; i < n; i++)
            if (strcmp(classes[i], t.cur_cls) == 0) found = true;
        if (!found) t.cur_cls[0] = '\0';
    }
    if (t.cur_cls[0]) LOG_INFO("lms-teacher: active class restored: %s", t.cur_cls);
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
    /* 会话号：秒级时间 + 进程号，重启必变，且截断到 31 位避免和 lms_msg
       的整数解析打架。0 保留给"老教师端不发此字段"的语义，所以兜到 1。 */
    t.session = (unsigned)(((unsigned long long)time(NULL) * 2654435761ULL) ^
                           ((unsigned)GetCurrentProcessId() << 16));
    t.session &= 0x7FFFFFFFu;
    if (t.session == 0) t.session = 1;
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
    load_cur_class();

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
        strncpy(o->build, p->build, sizeof(o->build) - 1);
        strncpy(o->arch, p->arch, sizeof(o->arch) - 1);
        o->upd_state = p->upd_state;
        o->upd_pct = p->upd_pct;
        strncpy(o->upd_info, p->upd_info, sizeof(o->upd_info) - 1);
        o->reboot_state = p->reboot_state;
        o->power_kind = p->power_kind;
        strncpy(o->reboot_info, p->reboot_info, sizeof(o->reboot_info) - 1);
        o->scr_state = p->scr_state;
        o->scr_pct = p->scr_pct;
        o->scr_exit = p->scr_exit;
        strncpy(o->scr_info, p->scr_info, sizeof(o->scr_info) - 1);
        strncpy(o->mac, p->mac, sizeof(o->mac) - 1);
    }
    LeaveCriticalSection(&t.cs);
    return n;
}

/* ------------------------------------------------------------------ */
/* 富文本消息：分块下发                                               */
/* ------------------------------------------------------------------ */

/* 一次广播里混着"支持富文本"和"只支持纯文本"两种学生时，不能一半富文本
   一半纯文本——同一条消息会出现两张卡片（学生端按 id 去重，但纯文本那张
   是另一个帧类型，挡不住）。所以只要有一台不支持，整条降级成纯文本。 */
static int s_degraded_count;

int lms_teacher_rich_degraded(void) {
    return s_degraded_count;
}

/* 发 BEGIN：告诉学生端这条消息有多大、分几块。调用方必须持锁。 */
static void rich_send_begin_locked(lms_peer_t* p, lms_msg_rec_t* r) {
    char lens[128] = "", ws[128] = "", hs[128] = "", crcs[256] = "";
    /* 组装完整性校验：BEGIN 带 RTF 与每张图的 CRC32，学生端在 END 时比对。
       此前只有总长比对，分块重发错位拼接时长度仍对得上、坏内容照样显示。 */
    char rtf_crc_s[16] = "";
    _snprintf(rtf_crc_s, sizeof(rtf_crc_s), "%u",
              lms_rich_crc(r->rich_rtf, r->rich_rtf_len));
    for (int i = 0; i < r->rich_img_n; i++) {
        char one[16];

        _snprintf(one, sizeof(one), "%s%d", i ? "," : "", r->rich_img_len[i]);
        strncat(lens, one, sizeof(lens) - strlen(lens) - 1);

        /* 宽高是给接收端排版用的（缩略图比例、图片查看窗），缺失时学生端
           只能等解码后才知道尺寸——两边都留着，别只发长度。 */
        _snprintf(one, sizeof(one), "%s%d", i ? "," : "", r->rich_img_w[i]);
        strncat(ws, one, sizeof(ws) - strlen(ws) - 1);
        _snprintf(one, sizeof(one), "%s%d", i ? "," : "", r->rich_img_h[i]);
        strncat(hs, one, sizeof(hs) - strlen(hs) - 1);

        _snprintf(one, sizeof(one), "%s%u", i ? "," : "",
                  lms_rich_crc(r->rich_img[i], r->rich_img_len[i]));
        strncat(crcs, one, sizeof(crcs) - strlen(crcs) - 1);
    }

    lms_msg_t b;
    lms_msg_init(&b, LMS_T_MSG_RICH_BEGIN);
    lms_msg_add_int(&b, "id", r->id);
    lms_msg_add_int(&b, "s", r->session);
    lms_msg_add_int(&b, "need_ack", r->need_ack ? 1 : 0);
    lms_msg_add_int(&b, "sticky", r->sticky ? 1 : 0);
    lms_msg_add_int(&b, "rtf_len", r->rich_rtf_len);
    lms_msg_add_int(&b, "img_n", r->rich_img_n);
    lms_msg_add_int(&b, "total", r->chunk_n);
    lms_msg_add(&b, "img_len", lens);
    lms_msg_add(&b, "img_w", ws);
    lms_msg_add(&b, "img_h", hs);
    lms_msg_add(&b, "rtf_crc", rtf_crc_s);
    lms_msg_add(&b, "img_crc", crcs);
    lms_msg_add(&b, "title", r->title);
    peer_enqueue(p, b.b.p, b.b.len);
    lms_msg_free(&b);

    p->rich_active = true;
    p->rich_id = r->id;
    p->rich_session = r->session;
    p->rich_seq = 0;
    p->rich_total = r->chunk_n;
    p->rich_at = GetTickCount();
    p->rich_try = 0;
}

/* 发第 p->rich_seq 块。调用方必须持锁。 */
static void rich_send_chunk_locked(lms_peer_t* p) {
    if (!p->rich_active) return;
    lms_msg_rec_t* r = rec_find_locked(p->rich_id, p->rich_session);
    if (!r || !r->rich) { p->rich_active = false; return; }

    if (p->rich_seq >= r->chunk_n) {
        /* 收齐了，发 END 收尾 */
        lms_msg_t e;
        lms_msg_init(&e, LMS_T_MSG_RICH_END);
        lms_msg_add_int(&e, "id", p->rich_id);
        lms_msg_add_int(&e, "s", p->rich_session);
        peer_enqueue(p, e.b.p, e.b.len);
        lms_msg_free(&e);
        p->rich_active = false;
        LOG_INFO("lms-teacher: rich msg %u/%u done for %s",
                 p->rich_session, p->rich_id, p->ip);
        return;
    }

    const lms_chunk_t* c = &r->chunks[p->rich_seq];
    const unsigned char* data;
    int len;
    if (c->seg == 0) {
        data = (const unsigned char*)r->rich_rtf + c->off;
        len = c->len;
    } else {
        data = r->rich_img[c->idx] + c->off;
        len = c->len;
    }

    char* b64 = lms_b64_encode(data, len);
    if (!b64) { p->rich_active = false; return; }

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG_RICH_CHUNK);
    lms_msg_add_int(&m, "id", p->rich_id);
    lms_msg_add_int(&m, "s", p->rich_session);
    lms_msg_add_int(&m, "seq", p->rich_seq);
    lms_msg_add_int(&m, "seg", c->seg);
    lms_msg_add_int(&m, "idx", c->idx);
    lms_msg_add(&m, "data", b64);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
    free(b64);

    p->rich_at = GetTickCount();
    p->rich_try = 0;
}

/* 学生端回 ACK：它已经收下 seq 这块，请求 seq+1。 */
static void handle_rich_ack(lms_peer_t* p, const char* payload) {
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    unsigned sess = (unsigned)lms_msg_get_int(payload, "s", 0);
    int seq = lms_msg_get_int(payload, "seq", -1);
    if (!p->rich_active || id != p->rich_id || seq < 0) return;
    if (sess && p->rich_session && sess != p->rich_session) return;

    EnterCriticalSection(&t.cs);
    /* ACK 的 seq 语义是"接下来要哪一块"：学生端收完 BEGIN 就请求第 0 块，
       收完第 N 块就请求第 N+1 块。这里直接照它说的发。 */
    p->rich_seq = seq;
    rich_send_chunk_locked(p);
    LeaveCriticalSection(&t.cs);
}

/* 超时重发：3 秒没等到 ACK 就把当前块再发一遍，最多两次。 */
static void rich_tick_locked(void) {
    DWORD now = GetTickCount();
    bool changed = false;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online || !p->rich_active) continue;
        if (now - p->rich_at < 3000) continue;
        if (p->rich_try >= 2) {
            LOG_WARN("lms-teacher: rich msg %u/%u timeout on %s",
                     p->rich_session, p->rich_id, p->ip);
            p->rich_active = false;
            changed = true;
            continue;
        }
        p->rich_try++;
        rich_send_chunk_locked(p);
        changed = true;
    }
    if (changed) t.ver++;
}

int lms_teacher_send_rich(const char** ips, int n, bool all,
                           const char* title, const lms_teacher_rich_t* rich,
                           const char* plain, bool need_ack, bool sticky) {
    if (!t.th) return -1;
    /* 标题字段保留在帧里（老学生端还会读），但界面已经不发标题了，
       空标题必须放行，否则新教师端一条消息都发不出去。 */
    if (!rich && (!plain || !plain[0])) return -2;
    if (!all && (!ips || n <= 0)) return -2;
    if (rich && rich->rtf_len > LMS_MAX_RTF) return -3;

    s_degraded_count = 0;

    if (rich) {
        int total = 0, unsupported = 0;
        EnterCriticalSection(&t.cs);
        for (int i = 0; i < LMS_MAX_PEERS; i++) {
            lms_peer_t* p = &t.peers[i];
            if (!p->used || !p->online) continue;
            if (!all && !target_match(p, ips, n)) continue;
            total++;
            if (!strstr(p->caps, LMS_CAP_RICHMSG)) unsupported++;
        }
        LeaveCriticalSection(&t.cs);

        if (total == 0) return -4;
        if (unsupported > 0) {
            /* 有人只认纯文本：整条降级，别做一半一半 */
            char pbuf[LMS_MAX_BODY] = "";
            lms_rich_to_plain(rich->rtf, rich->rtf_len, pbuf, sizeof(pbuf));
            if (!pbuf[0]) return -2;
            s_degraded_count = unsupported;
            return lms_teacher_send_msg(ips, n, all, title, pbuf, need_ack, sticky);
        }
    }

    EnterCriticalSection(&t.cs);
    unsigned id = ++t.msg_seq;
    if (sticky) need_ack = false;

    lms_msg_rec_t* rec = rec_new_locked(id, all, need_ack, sticky, title, "");

    if (rich) {
        rec->rich = true;
        rec->rich_rtf = (char*)malloc((size_t)rich->rtf_len);
        if (!rec->rich_rtf) {
            rec->used = false;
            LeaveCriticalSection(&t.cs);
            return -5;
        }
        memcpy(rec->rich_rtf, rich->rtf, (size_t)rich->rtf_len);
        rec->rich_rtf_len = rich->rtf_len;
        rec->rich_img_n = rich->img_n;
        for (int i = 0; i < rich->img_n && i < LMS_MAX_MSG_IMG; i++) {
            rec->rich_img[i] = (unsigned char*)malloc((size_t)rich->img[i].len);
            if (!rec->rich_img[i]) continue;
            memcpy(rec->rich_img[i], rich->img[i].png, (size_t)rich->img[i].len);
            rec->rich_img_len[i] = rich->img[i].len;
            rec->rich_img_w[i] = rich->img[i].w;
            rec->rich_img_h[i] = rich->img[i].h;
        }
        /* 块目录：rtf 的块在前，图片的块按序号在后。seq 是全局块号，
           学生端只要按 seq 依次请求就行，不用自己算偏移。 */
        for (int off = 0; off < rec->rich_rtf_len && rec->chunk_n < LMS_MAX_CHUNKS;
             off += LMS_MAX_CHUNK) {
            lms_chunk_t* c = &rec->chunks[rec->chunk_n++];
            c->seg = 0;
            c->idx = 0;
            c->off = off;
            c->len = (rec->rich_rtf_len - off < LMS_MAX_CHUNK)
                     ? rec->rich_rtf_len - off : LMS_MAX_CHUNK;
        }
        for (int i = 0; i < rec->rich_img_n; i++) {
            int len = rec->rich_img_len[i];
            for (int off = 0; off < len && rec->chunk_n < LMS_MAX_CHUNKS; off += LMS_MAX_CHUNK) {
                lms_chunk_t* c = &rec->chunks[rec->chunk_n++];
                c->seg = 1;
                c->idx = (unsigned char)i;
                c->off = off;
                c->len = (len - off < LMS_MAX_CHUNK) ? len - off : LMS_MAX_CHUNK;
            }
        }
    }

    char lens[128] = "";
    if (rich) {
        for (int i = 0; i < rec->rich_img_n; i++) {
            char one[16];
            _snprintf(one, sizeof(one), "%s%d", i ? "," : "", rec->rich_img_len[i]);
            strncat(lens, one, sizeof(lens) - strlen(lens) - 1);
        }
    }

    int cnt = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        if (!strstr(p->caps, LMS_CAP_RICHMSG)) continue;

        if (!sticky) {
            p->msg_id = id;
            p->msg_session = t.session;
            p->msg_state = LMS_MS_SENT;
            p->revoke_wait = false;
        }
        rec_add_target(rec, p->ip);
        rich_send_begin_locked(p, rec);
        cnt++;
    }
    if (cnt == 0) rec->used = false;
    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: rich msg %u sent to %d student(s), chunks=%d, imgs=%d",
             id, cnt, rec->chunk_n, rec->rich_img_n);
    return cnt;
}

int lms_teacher_send_msg(const char** ips, int n, bool all,
                         const char* title, const char* body, bool need_ack,
                         bool sticky) {
    if (!t.th) return 0;
    int cnt = 0;

    EnterCriticalSection(&t.cs);
    unsigned id = ++t.msg_seq;

    /* 常驻消息不要确认：它就是不拦人的那种通知 */
    if (sticky) need_ack = false;

    if (all && !sticky && t.msg_active) {
        /* 新的全班消息把旧卡片撤掉，避免学生屏上叠一堆待确认。
           常驻消息不走这里：它不该被后来的普通消息顶掉。 */
        lms_msg_t old;
        lms_msg_init(&old, LMS_T_MSG_CLEAR);
        lms_msg_add_int(&old, "id", t.msg_id);
        if (t.session) lms_msg_add_int(&old, "s", t.session);
        for (int i = 0; i < LMS_MAX_PEERS; i++)
            if (t.peers[i].used && t.peers[i].online)
                peer_enqueue(&t.peers[i], old.b.p, old.b.len);
        lms_msg_free(&old);
    }

    lms_msg_t m;
    lms_msg_init(&m, sticky ? LMS_T_MSG_PIN : LMS_T_MSG);
    lms_msg_add_int(&m, "id", id);
    lms_msg_add_int(&m, "s", t.session);
    lms_msg_add_int(&m, "need_ack", need_ack ? 1 : 0);
    lms_msg_add(&m, "title", title ? title : "");
    lms_msg_add(&m, "body", body ? body : "");

    /* 常驻消息不占 msg_active：那条状态专门给"断线补发的一次消息"用，
       HELLO 里按类型重发会把常驻消息错发成普通消息。常驻消息由记录表补发。 */
    if (all && !sticky) {
        t.msg_active = true;
        t.msg_id = id;
        t.msg_need_ack = need_ack;
        strncpy(t.msg_title, title ? title : "", sizeof(t.msg_title) - 1);
        t.msg_title[sizeof(t.msg_title) - 1] = '\0';
        strncpy(t.msg_body, body ? body : "", sizeof(t.msg_body) - 1);
        t.msg_body[sizeof(t.msg_body) - 1] = '\0';
    }

    /* 先建发送记录，再逐台入队：撤回按钮靠它定位目标，
       没有目标的记录（全离线）不保留，免得按钮指向一条空记录。 */
    lms_msg_rec_t* rec = rec_new_locked(id, all, need_ack, sticky, title, body);

    /* 新的常驻消息顶掉旧的：学生端也是替换显示，旧记录留着只会让
       "当前常驻"和撤回目标分不清。 */
    if (sticky) {
        for (int i = 0; i < LMS_MSG_RECORDS; i++) {
            lms_msg_rec_t* o = &t.msgs[i];
            if (o != rec && o->used && o->sticky && o->state == LMS_REC_LIVE)
                o->state = LMS_REC_CLOSED;
        }
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        /* 常驻消息不占 peer 的"消息确认"状态：那一列表示的是需要确认的一次消息 */
        if (!sticky) {
            p->msg_id = id;
            p->msg_session = t.session;
            p->msg_state = LMS_MS_SENT;
            p->revoke_wait = false;
        }
        rec_add_target(rec, p->ip);
        peer_enqueue(p, m.b.p, m.b.len);
        cnt++;
    }
    if (cnt == 0) rec->used = false;
    lms_msg_free(&m);
    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("lms-teacher: message %u sent to %d student(s), all=%d, ack=%d",
             id, cnt, all ? 1 : 0, need_ack ? 1 : 0);
    return cnt;
}

bool lms_teacher_last_msg(lms_msg_info_t* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!t.th) return false;

    EnterCriticalSection(&t.cs);
    lms_msg_rec_t* r = rec_last_locked();
    if (!r) { LeaveCriticalSection(&t.cs); return false; }

    out->id       = r->id;
    out->state    = r->state;
    out->need_ack = r->need_ack;
    out->all      = r->all;
    out->sent_at  = r->sent_at;
    out->total    = r->n;
    strncpy(out->title, r->title, sizeof(out->title) - 1);

    for (int k = 0; k < r->n; k++) {
        switch (r->ts[k]) {
        case LMS_TS_DONE:    out->done++;    break;
        case LMS_TS_TIMEOUT: out->timeout++; break;
        case LMS_TS_ACKED:   out->acked++;   break;
        case LMS_TS_OFFLINE: out->offline++; break;
        default:
            /* 还没撤回时，WAIT 只表示"已下发"；实时看 peer 是否已确认 */
            if (r->state == LMS_REC_LIVE) {
                lms_peer_t* p = peer_by_ip_locked(r->ip[k]);
                if (p && p->msg_id == r->id && p->msg_session == r->session &&
                    p->msg_state == LMS_MS_CONFIRMED) { out->acked++; break; }
            }
            out->waiting++;
            break;
        }
    }
    /* 全部确认：界面上显示"已关闭"，不改记录状态（再点撤回仍会走一遍） */
    if (r->state == LMS_REC_LIVE && r->n > 0 && out->acked == r->n)
        out->state = LMS_REC_CLOSED;

    LeaveCriticalSection(&t.cs);
    return true;
}

/* 撤回一条记录。调用方必须持锁。
   撤回不设时间窗口：记录还在就能撤。
   返回发出的 CLEAR 帧数；负值是错误码（-1 没有记录 / -3 已全部确认）。 */
static int recall_record_locked(lms_msg_rec_t* r) {
    if (!r) return -1;
    if (r->state == LMS_REC_REVOKED) return 0;
    if (r->state == LMS_REC_CLOSED)  return -3;

    /* 关键：撤掉"当前广播"标记。否则断线学生在撤回之后重连，HELLO 分支
       会按 msg_active 把这条已撤的消息又补发一次。 */
    if (t.msg_active && t.msg_id == r->id) {
        t.msg_active = false;
        t.msg_id = 0;
    }

    int sent = 0;
    for (int k = 0; k < r->n; k++) {
        if (r->ts[k] != LMS_TS_WAIT) continue;

        lms_peer_t* p = peer_by_ip_locked(r->ip[k]);
        if (!p) { r->ts[k] = LMS_TS_OFFLINE; continue; }

        /* 学生早就点了确认：卡片已经关了，不用发 CLEAR */
        if (p->msg_id == r->id && p->msg_session == r->session &&
            p->msg_state == LMS_MS_CONFIRMED) {
            r->ts[k] = LMS_TS_ACKED;
            continue;
        }

        /* 老学生端不认识 MSG_CLEAR，帧发过去也只会记一条 debug 日志。
           照发（无害），但留痕：超时后界面显示"未回执"就是它的表现。 */
        if (!strstr(p->caps, LMS_CAP_RECALL))
            LOG_WARN("lms-teacher: %s does not declare %s; recall may not take effect",
                     p->ip, LMS_CAP_RECALL);

        send_clear_to(p, r->id, r->session);
        r->retry_at[k] = GetTickCount();
        r->try_n[k] = 1;
        p->revoke_id = r->id;
        p->revoke_session = r->session;
        p->revoke_at = GetTickCount();
        p->revoke_try = 1;
        p->revoke_wait = true;
        if (p->msg_id == r->id && p->msg_session == r->session)
            p->msg_state = LMS_MS_REVOKE_PENDING;
        sent++;
    }

    r->state = LMS_REC_REVOKING;   /* 没有 WAIT 目标时下面会直接转 REVOKED */
    rec_refresh_locked(r);
    t.ver++;

    LOG_INFO("lms-teacher: recall msg %u/%u -> %d student(s), state=%d",
             r->session, r->id, sent, r->state);
    return sent;
}

int lms_teacher_recall_last(void) {
    if (!t.th) return -1;

    EnterCriticalSection(&t.cs);
    int rc = recall_record_locked(rec_last_locked());
    LeaveCriticalSection(&t.cs);
    return rc;
}

/* 当前有没有还挂在学生屏上的常驻消息。
   只算 LIVE：撤回中/已撤回的交给"最近一条"的状态展示。 */
bool lms_teacher_pin_active(void) {
    if (!t.th) return false;

    EnterCriticalSection(&t.cs);
    lms_msg_rec_t* r = rec_last_pin_locked();
    bool on = (r && r->state == LMS_REC_LIVE);
    LeaveCriticalSection(&t.cs);
    return on;
}

/* 撤回常驻消息：挂多久都能撤 */
int lms_teacher_recall_pin(void) {
    if (!t.th) return -1;

    EnterCriticalSection(&t.cs);
    int rc = recall_record_locked(rec_last_pin_locked());
    LeaveCriticalSection(&t.cs);
    return rc;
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
        /* 配置/守护是高危下发：未通过 AUTH（老客户端、空密钥、验签失败）
           一律不发，直接计失败并在行内说明原因。 */
        if (!p->authed) {
            if (guard) { p->guard_state = 3; strcpy(p->guard_info, "未授权：需新版客户端并配置共享密钥"); t.guard_total++; t.guard_fail++; }
            else       { p->cfg_state = 3;   strcpy(p->cfg_info, "未授权：需新版客户端并配置共享密钥");   t.cfg_total++;   t.cfg_fail++; }
            continue;
        }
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

/* ------------------------------------------------------------------ */
/* 批量更新：按目标机架构选包、拉模式分块下发                          */
/* ------------------------------------------------------------------ */

/* 一块 16KB，base64 后约 21.8KB，加字段头远低于 64KB 帧限。
   之所以不一次推完：peer 的发送队列超过 256KB 会被整个清空（见 peer_enqueue），
   几 MB 的包灌进去等于白丢。拉模式让每台任何时刻最多一块在途。 */
#define UPD_CHUNK_TIMEOUT_MS  5000
#define UPD_CHUNK_RETRY       3

static struct {
    bool      active;
    unsigned  id;                             /* 会话号，换包时变 */
    int       npkg;
    lms_pkg_t pkg[LMS_PKG_SLOTS];
    unsigned char* data[LMS_PKG_SLOTS];
    int       len[LMS_PKG_SLOTS];
    int       total[LMS_PKG_SLOTS];           /* 块数 */
} s_upd;

static void upd_reset(void) {
    for (int i = 0; i < s_upd.npkg; i++)
        if (s_upd.data[i]) { free(s_upd.data[i]); s_upd.data[i] = NULL; }

    /* 旧会话作废：还在传的机器回到空闲，否则 tick 会拿旧的 upd_slot
       去访问已经释放的包数据。已下载待生效(READY)的不动，还能点生效。 */
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (p->upd_state == LMS_UPD_QUEUED || p->upd_state == LMS_UPD_SENDING) {
            p->upd_state = LMS_UPD_IDLE;
            p->upd_slot = -1;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "");
        }
    }
    memset(&s_upd, 0, sizeof(s_upd));
}

/* 把包整个读进内存：80 台共享同一份，比每台各读一次划算。 */
static bool upd_load(int slot) {
    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, s_upd.pkg[slot].path, -1,
                            wpath, MAX_PATH * 2) <= 0) return false;

    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) return false;

    _fseeki64(f, 0, SEEK_END);
    long long sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64LL * 1024 * 1024) { fclose(f); return false; }

    unsigned char* buf = (unsigned char*)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if ((long long)rd != sz) { free(buf); return false; }

    s_upd.data[slot]  = buf;
    s_upd.len[slot]   = (int)sz;
    s_upd.total[slot] = (int)((sz + LMS_MAX_CHUNK - 1) / LMS_MAX_CHUNK);

    /* 整包 HMAC（共享密钥派生）：登记时算好，UPD_BEGIN 下发。
       学生端验签通过才视为下载可信——伪造教师端没有共享密钥，造不出
       与其恶意包体匹配的 HMAC。此前只有帧内自带 sha256（发送方自证）。 */
    s_upd.pkg[slot].hmac[0] = '\0';
    {
        unsigned char key[32], mac[32];
        if (t.cfg && lms_derive_key(t.cfg->link.token, LMS_UPD_LABEL, key) &&
            util_hmac_sha256(key, 32, buf, (int)sz, mac))
            lms_hex_encode(mac, 32, s_upd.pkg[slot].hmac);
    }
    return true;
}

static void upd_send_chunk_locked(lms_peer_t* p, bool retry) {
    int slot = p->upd_slot;
    if (slot < 0 || slot >= s_upd.npkg) return;

    int total = s_upd.total[slot];
    if (p->upd_seq < 0 || p->upd_seq >= total) return;

    int off = p->upd_seq * LMS_MAX_CHUNK;
    int n = s_upd.len[slot] - off;
    if (n > LMS_MAX_CHUNK) n = LMS_MAX_CHUNK;
    if (n <= 0) return;

    char* b64 = lms_b64_encode(s_upd.data[slot] + off, n);
    if (!b64) {
        p->upd_state = LMS_UPD_FAILED;
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "内存不足");
        return;
    }

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_UPD_CHUNK);
    lms_msg_add_int(&m, "id", (long long)s_upd.id);
    lms_msg_add_int(&m, "seq", p->upd_seq);
    lms_msg_add(&m, "data", b64);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
    free(b64);

    if (!retry) p->upd_try = 0;
    p->upd_sent_at = GetTickCount();
    p->upd_pct = (int)((long long)(p->upd_seq + 1) * 100 / total);
    _snprintf(p->upd_info, sizeof(p->upd_info), "传输 %d%%", p->upd_pct);
    p->upd_info[sizeof(p->upd_info) - 1] = '\0';
}

static void upd_send_begin_locked(lms_peer_t* p) {
    int slot = p->upd_slot;
    if (slot < 0 || slot >= s_upd.npkg) return;
    lms_pkg_t* pk = &s_upd.pkg[slot];

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_UPD_BEGIN);
    lms_msg_add_int(&m, "id", (long long)s_upd.id);
    lms_msg_add(&m, "build", pk->build);
    lms_msg_add(&m, "arch", pk->arch);
    lms_msg_add_int(&m, "size", pk->size);
    lms_msg_add_int(&m, "chunk", LMS_MAX_CHUNK);
    lms_msg_add_int(&m, "total", s_upd.total[slot]);
    lms_msg_add(&m, "sha256", pk->sha256);
    if (pk->hmac[0]) lms_msg_add(&m, "hmac", pk->hmac);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);

    p->upd_state = LMS_UPD_SENDING;
    p->upd_seq = 0;
    p->upd_try = 0;
    p->upd_sent_at = GetTickCount();
    util_utf8_copy(p->upd_info, sizeof(p->upd_info), "准备接收");

    upd_send_chunk_locked(p, false);   /* TCP 有序，BEGIN 一定先到 */
}

int lms_teacher_update_start(const char** ips, int n, bool all, bool allow_same) {
    if (!t.th) return 0;

    int np = lms_update_pkg_count();
    if (np <= 0) return -1;
    if (np > LMS_PKG_SLOTS) np = LMS_PKG_SLOTS;

    EnterCriticalSection(&t.cs);

    /* 与脚本传送互斥：两边都在拉模式分块，不必要的并发只抢发送队列 */
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        if (t.peers[i].used && t.peers[i].scr_state == LMS_SCR_SENDING) {
            LeaveCriticalSection(&t.cs);
            return -3;
        }
    }

    upd_reset();
    s_upd.npkg = np;
    s_upd.id = GetTickCount();
    if (s_upd.id == 0) s_upd.id = 1;

    for (int i = 0; i < np; i++) {
        const lms_pkg_t* pk = lms_update_pkg_at(i);
        if (!pk) { s_upd.npkg = i; break; }
        s_upd.pkg[i] = *pk;
    }
    for (int i = 0; i < s_upd.npkg; i++) {
        if (!upd_load(i)) {
            upd_reset();
            LeaveCriticalSection(&t.cs);
            return -2;
        }
    }
    s_upd.active = true;

    /* 逐台决策：这里就是"按目标机架构自动选包"的落点。
       四种不满足条件的情况都记下原因，界面上能直接看到为什么跳过。 */
    int queued = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;

        p->upd_slot = -1;
        p->upd_pct = 0;

        if (!strstr(p->caps, LMS_CAP_UPDATE)) {
            p->upd_state = LMS_UPD_SKIPPED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "客户端过旧，需手工升级");
            continue;
        }

        /* 更新包要带 HMAC 验签：未 authed 的连接（老客户端、空密钥）推不了，
           否则伪造教师端可借教师机名义下发任意 exe（本轮审查 S1）。 */
        if (!p->authed) {
            p->upd_state = LMS_UPD_SKIPPED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "未授权：需新版客户端并配置共享密钥");
            continue;
        }

        int slot = -1;
        for (int k = 0; k < s_upd.npkg; k++) {
            if (_stricmp(s_upd.pkg[k].arch, p->arch) == 0) { slot = k; break; }
        }
        if (slot < 0) {
            p->upd_state = LMS_UPD_SKIPPED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "架构不符");
            continue;
        }

        int cmp = util_vercmp(p->build, s_upd.pkg[slot].build);
        if (cmp > 0) {
            /* 包比机器还旧：绝不降级，装错了功能会倒退 */
            p->upd_state = LMS_UPD_SKIPPED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "版本更高，不降级");
            continue;
        }
        if (cmp == 0 && !allow_same) {
            p->upd_state = LMS_UPD_SKIPPED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "已是最新");
            continue;
        }

        p->upd_slot = slot;
        p->upd_state = LMS_UPD_QUEUED;
        p->upd_id = s_upd.id;
        util_utf8_copy(p->upd_target, sizeof(p->upd_target), s_upd.pkg[slot].build);
        util_utf8_copy(p->upd_info, sizeof(p->upd_info),
                       cmp == 0 ? "强制覆盖" : "已排上");
        queued++;
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (p->used && p->online && p->upd_state == LMS_UPD_QUEUED)
            upd_send_begin_locked(p);
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("update: start id=%u queued=%d pkg=%d", s_upd.id, queued, s_upd.npkg);
    return queued;
}

/* 学生端每写完一块回 UPD_ACK，这里回下一块——拉模式，不需要限速器。 */
static void handle_upd_ack(lms_peer_t* p, const char* payload) {
    if (!s_upd.active) return;
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    int seq = lms_msg_get_int(payload, "seq", -1);
    if (id != s_upd.id) return;
    if (p->upd_state != LMS_UPD_SENDING) return;
    if (seq != p->upd_seq) return;          /* 重复或过期的 ACK，丢掉 */

    if (p->upd_slot < 0 || p->upd_slot >= s_upd.npkg) return;

    p->upd_seq++;
    p->upd_try = 0;

    if (p->upd_seq >= s_upd.total[p->upd_slot]) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_UPD_END);
        lms_msg_add_int(&m, "id", (long long)s_upd.id);
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);
        p->upd_pct = 100;
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "等待校验");
    } else {
        upd_send_chunk_locked(p, false);
    }
    t.ver++;
}

static void handle_upd_result(lms_peer_t* p, const char* payload) {
    char state[16] = "", reason[96] = "", build[32] = "";
    lms_msg_get(payload, "state", state, sizeof(state));
    lms_msg_get(payload, "reason", reason, sizeof(reason));
    lms_msg_get(payload, "build", build, sizeof(build));

    if (strcmp(state, "rejected") == 0) {
        p->upd_state = LMS_UPD_SKIPPED;
        p->upd_pct = 0;
    } else if (strcmp(state, "ready") == 0) {
        /* 只是下载完成。学生端不会自己装，等老师点「生效」。 */
        p->upd_state = LMS_UPD_READY;
        p->upd_pct = 100;
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "待生效");
    } else if (strcmp(state, "applying") == 0) {
        p->upd_state = LMS_UPD_APPLYING;
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "正在生效");
    } else if (strcmp(state, "applied") == 0) {
        p->upd_state = LMS_UPD_DONE;
        p->upd_pct = 100;
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "已生效");
        if (build[0]) util_utf8_copy(p->build, sizeof(p->build), build);
    } else if (strcmp(state, "failed") == 0) {
        p->upd_state = LMS_UPD_FAILED;
        p->upd_pct = 0;
    }
    if (reason[0]) util_utf8_copy(p->upd_info, sizeof(p->upd_info), reason);

    LOG_INFO("update: %s -> %s %s", p->ip, state, reason);
    t.ver++;
}

/* 每 200ms 由网络线程调一次（持锁）：当前块 5 秒没 ACK 就重发，三次为限。 */
static void upd_tick_locked(void) {
    if (!s_upd.active) return;
    DWORD now = GetTickCount();

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;

        /* 生效指令发出后学生端要重启再重连，正常几秒到十几秒。
           超过 3 分钟还没回来，就是替换失败了——不能让它一直显示"正在生效"。 */
        if (p->upd_state == LMS_UPD_APPLYING) {
            if (now - p->upd_sent_at > 180 * 1000) {
                p->upd_state = LMS_UPD_FAILED;
                util_utf8_copy(p->upd_info, sizeof(p->upd_info), "生效超时，未重连");
                t.ver++;
            }
            continue;
        }

        if (p->upd_state != LMS_UPD_SENDING) continue;
        if (now - p->upd_sent_at < UPD_CHUNK_TIMEOUT_MS) continue;

        if (p->upd_try >= UPD_CHUNK_RETRY) {
            p->upd_state = LMS_UPD_FAILED;
            util_utf8_copy(p->upd_info, sizeof(p->upd_info), "传输超时");
            continue;
        }
        p->upd_try++;
        upd_send_chunk_locked(p, true);
    }
}

int lms_teacher_update_apply(const char** ips, int n, bool all) {
    int cnt = 0;
    EnterCriticalSection(&t.cs);

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        /* 只有"已下载待生效"的才发：没下完就点生效，学生端也没得装 */
        if (p->upd_state != LMS_UPD_READY) continue;

        lms_msg_t m;
        lms_msg_init(&m, LMS_T_UPD_APPLY);
        lms_msg_add_int(&m, "id", (long long)p->upd_id);
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);

        p->upd_state = LMS_UPD_APPLYING;
        p->upd_sent_at = GetTickCount();
        util_utf8_copy(p->upd_info, sizeof(p->upd_info), "已下发生效");
        cnt++;
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("update: apply sent to %d student(s)", cnt);
    return cnt;
}

void lms_teacher_update_stats(int* total, int* ready, int* done,
                              int* failed, int* skipped) {
    int a = 0, b = 0, c = 0, d = 0, e = 0;

    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        switch (p->upd_state) {
        case LMS_UPD_QUEUED:
        case LMS_UPD_SENDING:  a++; break;
        case LMS_UPD_READY:
        case LMS_UPD_APPLYING: b++; break;
        case LMS_UPD_DONE:     c++; break;
        case LMS_UPD_FAILED:   d++; break;
        case LMS_UPD_SKIPPED:  e++; break;
        default: break;
        }
    }
    LeaveCriticalSection(&t.cs);

    if (total)   *total = a;
    if (ready)   *ready = b;
    if (done)    *done = c;
    if (failed)  *failed = d;
    if (skipped) *skipped = e;
}

/* ---- 批量执行脚本 ---- */

/* 同一时刻只跑一个脚本会话（传送或本地二选一）。结构与 s_upd 平行：
   传送模式整文件读进内存拉模式分块；本地模式不读文件、data 为空，
   s_scr.local_path/expect_sha256 供 EXEC 时下发给每台机器。 */
static struct {
    bool      active;
    unsigned  id;
    bool      local;
    lms_script_pkg_t pkg;
    char      hmac[65];
    unsigned char* data;
    int       len;
    int       total;
    char      local_path[1024];
    char      expect_sha[65];
} s_scr;

/* 清理会话内存（不进锁外调用处须保证已持 t.cs 或单线程时机） */
static void scr_session_clear_locked(void) {
    if (s_scr.data) { free(s_scr.data); s_scr.data = NULL; }
    memset(&s_scr, 0, sizeof(s_scr));
}

/* 全部机器的脚本状态回到空闲。传送中的发 ABORT 让学生端删 .part；
   执行中的不发（学生端没有中止语义，执行完的回执按 id 过滤直接丢弃）。 */
static void scr_clear_states_locked(void) {
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (p->scr_state == LMS_SCR_SENDING && p->online) {
            lms_msg_t m;
            lms_msg_init(&m, LMS_T_SCRIPT_ABORT);
            lms_msg_add_int(&m, "id", (long long)p->scr_id);
            peer_enqueue(p, m.b.p, m.b.len);
            lms_msg_free(&m);
        }
        p->scr_state = LMS_SCR_IDLE;
        p->scr_pct = 0;
        p->scr_exit = -1;
        p->scr_info[0] = '\0';
        p->scr_try = 0;
        p->scr_seq = 0;
        p->scr_done_at = 0;
    }
}

void lms_teacher_script_reset(void) {
    if (!t.th) return;
    EnterCriticalSection(&t.cs);
    scr_clear_states_locked();
    scr_session_clear_locked();
    t.ver++;
    LeaveCriticalSection(&t.cs);
}

/* 逐台决策（两种模式共用）：能力位、授权。决定 QUEUED 或 SKIPPED+原因。 */
static bool scr_decide_locked(lms_peer_t* p, const char* queued_info) {
    p->scr_pct = 0;
    p->scr_exit = -1;
    p->scr_try = 0;
    p->scr_seq = 0;
    p->scr_done_at = 0;
    if (!strstr(p->caps, LMS_CAP_SCRIPT)) {
        p->scr_state = LMS_SCR_SKIPPED;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "客户端过旧，需手工升级");
        return false;
    }
    if (!p->authed) {
        p->scr_state = LMS_SCR_SKIPPED;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "未授权：需新版客户端并配置共享密钥");
        return false;
    }
    p->scr_state = LMS_SCR_QUEUED;
    p->scr_id = s_scr.id;
    util_utf8_copy(p->scr_info, sizeof(p->scr_info), queued_info);
    return true;
}

static bool scr_any_upd_sending_locked(void) {
    for (int i = 0; i < LMS_MAX_PEERS; i++)
        if (t.peers[i].used && t.peers[i].upd_state == LMS_UPD_SENDING) return true;
    return false;
}

static void scr_send_chunk_locked(lms_peer_t* p, bool retry) {
    if (!s_scr.active || s_scr.local || !s_scr.data) return;
    if (p->scr_seq < 0 || p->scr_seq >= s_scr.total) return;

    int off = p->scr_seq * LMS_MAX_CHUNK;
    int n = s_scr.len - off;
    if (n > LMS_MAX_CHUNK) n = LMS_MAX_CHUNK;
    if (n <= 0) return;

    char* b64 = lms_b64_encode(s_scr.data + off, n);
    if (!b64) {
        p->scr_state = LMS_SCR_FAILED;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "内存不足");
        return;
    }
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_SCRIPT_CHUNK);
    lms_msg_add_int(&m, "id", (long long)s_scr.id);
    lms_msg_add_int(&m, "seq", p->scr_seq);
    lms_msg_add(&m, "data", b64);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);
    free(b64);

    if (!retry) p->scr_try = 0;
    p->scr_sent_at = GetTickCount();
    p->scr_pct = (int)((long long)(p->scr_seq + 1) * 100 / s_scr.total);
    _snprintf(p->scr_info, sizeof(p->scr_info), "下发脚本 %d%%", p->scr_pct);
    p->scr_info[sizeof(p->scr_info) - 1] = '\0';
}

static void scr_send_begin_locked(lms_peer_t* p) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_SCRIPT_BEGIN);
    lms_msg_add_int(&m, "id", (long long)s_scr.id);
    lms_msg_add(&m, "name", s_scr.pkg.name);
    lms_msg_add(&m, "ext", s_scr.pkg.ext);
    lms_msg_add_int(&m, "size", s_scr.pkg.size);
    lms_msg_add_int(&m, "chunk", LMS_MAX_CHUNK);
    lms_msg_add_int(&m, "total", s_scr.total);
    lms_msg_add(&m, "sha256", s_scr.pkg.sha256);
    if (s_scr.hmac[0]) lms_msg_add(&m, "hmac", s_scr.hmac);
    peer_enqueue(p, m.b.p, m.b.len);
    lms_msg_free(&m);

    p->scr_state = LMS_SCR_SENDING;
    p->scr_seq = 0;
    p->scr_try = 0;
    p->scr_sent_at = GetTickCount();
    util_utf8_copy(p->scr_info, sizeof(p->scr_info), "准备接收");

    scr_send_chunk_locked(p, false);
}

int lms_teacher_script_start(const char** ips, int n, bool all) {
    const lms_script_pkg_t* pk = lms_script_pkg();
    if (!pk) return -1;
    if (!t.th) return 0;

    EnterCriticalSection(&t.cs);

    if (scr_any_upd_sending_locked()) {
        LeaveCriticalSection(&t.cs);
        return -3;
    }

    /* 读整文件并算整包 HMAC（与更新包同一套路，标签换成脚本专用） */
    unsigned char* buf = NULL;
    long long fsize = 0;
    {
        WCHAR wpath[MAX_PATH * 2] = L"";
        if (MultiByteToWideChar(CP_UTF8, 0, pk->path, -1, wpath, MAX_PATH * 2) <= 0) {
            LeaveCriticalSection(&t.cs);
            return -2;
        }
        FILE* f = NULL;
        if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) {
            LeaveCriticalSection(&t.cs);
            return -2;
        }
        _fseeki64(f, 0, SEEK_END);
        fsize = _ftelli64(f);
        _fseeki64(f, 0, SEEK_SET);
        if (fsize <= 0 || fsize > LMS_SCRIPT_MAX_SIZE) { fclose(f); LeaveCriticalSection(&t.cs); return -2; }
        buf = (unsigned char*)malloc((size_t)fsize);
        if (!buf) { fclose(f); LeaveCriticalSection(&t.cs); return -2; }
        size_t rd = fread(buf, 1, (size_t)fsize, f);
        fclose(f);
        if ((long long)rd != fsize) {
            free(buf);
            LeaveCriticalSection(&t.cs);
            return -2;
        }
    }

    scr_clear_states_locked();
    scr_session_clear_locked();
    s_scr.active = true;
    s_scr.local = false;
    s_scr.id = GetTickCount();
    if (s_scr.id == 0) s_scr.id = 1;
    s_scr.pkg = *pk;
    s_scr.data = buf;
    s_scr.len = (int)fsize;
    s_scr.total = (int)((fsize + LMS_MAX_CHUNK - 1) / LMS_MAX_CHUNK);
    s_scr.hmac[0] = '\0';
    {
        unsigned char key[32], mac[32];
        if (t.cfg && lms_derive_key(t.cfg->link.token, LMS_SCR_LABEL, key) &&
            util_hmac_sha256(key, 32, buf, (int)fsize, mac))
            lms_hex_encode(mac, 32, s_scr.hmac);
    }

    int queued = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        if (scr_decide_locked(p, "已排上")) queued++;
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (p->used && p->online && p->scr_state == LMS_SCR_QUEUED)
            scr_send_begin_locked(p);
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("script: start id=%u queued=%d file=%s", s_scr.id, queued, s_scr.pkg.name);
    return queued;
}

int lms_teacher_script_start_local(const char** ips, int n, bool all,
                                   const char* local_path, const char* expect_sha256) {
    char err[128] = "";
    if (!lms_scr_local_path_ok(local_path, err, sizeof(err))) return -1;
    if (expect_sha256 && expect_sha256[0] && strlen(expect_sha256) != 64) return -1;
    if (!t.th) return 0;

    EnterCriticalSection(&t.cs);

    if (scr_any_upd_sending_locked()) {
        LeaveCriticalSection(&t.cs);
        return -3;
    }

    scr_clear_states_locked();
    scr_session_clear_locked();
    s_scr.active = true;
    s_scr.local = true;
    s_scr.id = GetTickCount();
    if (s_scr.id == 0) s_scr.id = 1;
    util_utf8_copy(s_scr.local_path, sizeof(s_scr.local_path), local_path);
    util_utf8_copy(s_scr.expect_sha, sizeof(s_scr.expect_sha),
                   expect_sha256 ? expect_sha256 : "");
    for (char* c = s_scr.expect_sha; *c; c++) *c = (char)tolower((unsigned char)*c);

    int queued = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;
        if (scr_decide_locked(p, "待执行（本地脚本）")) queued++;
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("script: local start id=%u queued=%d path=%s", s_scr.id, queued, local_path);
    return queued;
}

int lms_teacher_script_exec(const char** ips, int n, bool all,
                            int timeout_sec, const char* args) {
    if (!t.th) return 0;
    if (timeout_sec < 1) timeout_sec = 120;
    if (timeout_sec > 3600) timeout_sec = 3600;
    if (!args) args = "";

    int cnt = 0;
    EnterCriticalSection(&t.cs);

    if (t.attend_active) {
        LeaveCriticalSection(&t.cs);
        return -2;
    }

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        if (!all && !target_match(p, ips, n)) continue;

        bool eligible = s_scr.local
            ? (p->scr_state == LMS_SCR_QUEUED)
            : (p->scr_state == LMS_SCR_READY);
        if (!eligible) continue;

        lms_msg_t m;
        lms_msg_init(&m, LMS_T_SCRIPT_EXEC);
        lms_msg_add_int(&m, "id", (long long)p->scr_id);
        lms_msg_add(&m, "mode", s_scr.local ? "local" : "trans");
        lms_msg_add_int(&m, "timeout", timeout_sec);
        if (args[0]) lms_msg_add(&m, "args", args);
        if (s_scr.local) {
            lms_msg_add(&m, "path", s_scr.local_path);
            if (s_scr.expect_sha[0]) lms_msg_add(&m, "sha256", s_scr.expect_sha);
        }
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);

        p->scr_state = LMS_SCR_RUNNING;
        p->scr_timeout_sec = timeout_sec;
        p->scr_sent_at = GetTickCount();
        p->scr_done_at = 0;
        p->scr_exit = -1;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "已下发执行…");
        cnt++;
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("script: exec sent to %d student(s) timeout=%d local=%d",
             cnt, timeout_sec, s_scr.local ? 1 : 0);
    return cnt > 0 ? cnt : -1;
}

static void handle_scr_ack(lms_peer_t* p, const char* payload) {
    if (!s_scr.active || s_scr.local) return;
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    int seq = lms_msg_get_int(payload, "seq", -1);
    if (id != s_scr.id) return;
    if (p->scr_state != LMS_SCR_SENDING) return;
    if (seq != p->scr_seq) return;

    p->scr_seq++;
    p->scr_try = 0;

    if (p->scr_seq >= s_scr.total) {
        lms_msg_t m;
        lms_msg_init(&m, LMS_T_SCRIPT_END);
        lms_msg_add_int(&m, "id", (long long)s_scr.id);
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);
        p->scr_pct = 100;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "等待校验");
    } else {
        scr_send_chunk_locked(p, false);
    }
    t.ver++;
}

/* 摘要里拼一句话原因：优先回执 reason，其次 stderr 首行（err 已单行化） */
static void scr_summary_from_result(lms_peer_t* p, const char* state,
                                    const char* reason, const char* err,
                                    int exit_code, long dur_ms) {
    char first_err[96] = "";
    if (err && err[0]) {
        const char* nl = strstr(err, "\\n");
        size_t m = nl ? (size_t)(nl - err) : strlen(err);
        if (m >= sizeof(first_err)) m = sizeof(first_err) - 1;
        memcpy(first_err, err, m);
        first_err[m] = '\0';
    }
    const char* why = reason[0] ? reason : first_err;
    double secs = dur_ms / 1000.0;

    if (strcmp(state, "running") == 0) {
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "执行中…");
    } else if (strcmp(state, "done") == 0) {
        _snprintf(p->scr_info, sizeof(p->scr_info),
                  "成功 · %.1fs", secs);
    } else if (strcmp(state, "timeout") == 0) {
        _snprintf(p->scr_info, sizeof(p->scr_info),
                  "执行超时%s%s", why[0] ? " · " : "", why);
    } else if (strcmp(state, "rejected") == 0) {
        _snprintf(p->scr_info, sizeof(p->scr_info), "被拒绝%s%s",
                  why[0] ? " · " : "", why);
    } else {
        _snprintf(p->scr_info, sizeof(p->scr_info),
                  "失败 · 退出码 %d%s%s", exit_code,
                  why[0] ? " · " : "", why);
    }
    p->scr_info[sizeof(p->scr_info) - 1] = '\0';
}

static void handle_scr_result(lms_peer_t* p, const char* payload) {
    char state[16] = "", reason[128] = "", err[2048] = "", ch[16] = "";
    long exit_code = lms_msg_get_int(payload, "exit", -1);
    long dur_ms = lms_msg_get_int(payload, "dur", 0);
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    lms_msg_get(payload, "state", state, sizeof(state));
    lms_msg_get(payload, "reason", reason, sizeof(reason));
    lms_msg_get(payload, "err", err, sizeof(err));
    lms_msg_get(payload, "ch", ch, sizeof(ch));

    /* 换批次后的迟到回执按会话号丢弃，避免旧结果覆盖新批次状态 */
    if (id != 0 && p->scr_id != 0 && id != p->scr_id) return;

    p->scr_exit = (int)exit_code;

    if (strcmp(state, "running") == 0) {
        p->scr_state = LMS_SCR_RUNNING;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info),
                       strcmp(ch, "service") == 0 ? "管理员执行中（服务）" :
                       strcmp(ch, "runas") == 0 ? "管理员执行中（授权）" :
                       "执行中…");
    } else if (strcmp(state, "done") == 0) {
        p->scr_state = LMS_SCR_DONE;
        p->scr_pct = 100;
        scr_summary_from_result(p, state, reason, err, (int)exit_code, dur_ms);
        p->scr_done_at = GetTickCount();
    } else if (strcmp(state, "timeout") == 0) {
        p->scr_state = LMS_SCR_FAILED;
        scr_summary_from_result(p, state, reason, err, (int)exit_code, dur_ms);
        p->scr_done_at = GetTickCount();
    } else if (strcmp(state, "rejected") == 0) {
        p->scr_state = LMS_SCR_SKIPPED;
        scr_summary_from_result(p, state, reason, err, (int)exit_code, dur_ms);
        p->scr_done_at = GetTickCount();
    } else if (strcmp(state, "ready") == 0) {
        /* 传送模式专用：校验通过，等老师点「执行」 */
        p->scr_state = LMS_SCR_READY;
        p->scr_pct = 100;
        util_utf8_copy(p->scr_info, sizeof(p->scr_info), "就绪，点「执行脚本」");
    } else if (strcmp(state, "failed") == 0) {
        p->scr_state = LMS_SCR_FAILED;
        scr_summary_from_result(p, state, reason, err, (int)exit_code, dur_ms);
        p->scr_done_at = GetTickCount();
    }
    p->scr_info[sizeof(p->scr_info) - 1] = '\0';

    LOG_INFO("script: %s -> %s exit=%ld %s", p->ip, state, exit_code, reason);
    t.ver++;
}

static void scr_tick_locked(void) {
    DWORD now = GetTickCount();

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;

        /* 终态保留 5 分钟后清回空闲，与重启那条线的留存策略一致 */
        if ((p->scr_state == LMS_SCR_DONE || p->scr_state == LMS_SCR_FAILED ||
             p->scr_state == LMS_SCR_SKIPPED) &&
            p->scr_done_at && now - p->scr_done_at > 300 * 1000) {
            p->scr_state = LMS_SCR_IDLE;
            p->scr_pct = 0;
            p->scr_exit = -1;
            p->scr_info[0] = '\0';
            p->scr_done_at = 0;
            t.ver++;
            continue;
        }

        if (!p->online) continue;

        /* 执行无回执超时：学生端单机超时已强杀，仅作断线兜底。
           判定的宽限是脚本超时 + 90 秒（授权弹窗等待、老机器慢重启的余量）。 */
        if (p->scr_state == LMS_SCR_RUNNING) {
            DWORD limit = (DWORD)(p->scr_timeout_sec > 0 ? p->scr_timeout_sec : 120) * 1000
                        + 90 * 1000;
            if (now - p->scr_sent_at > limit) {
                p->scr_state = LMS_SCR_FAILED;
                p->scr_done_at = now;
                util_utf8_copy(p->scr_info, sizeof(p->scr_info), "执行超时无回执");
                t.ver++;
            }
            continue;
        }

        if (!s_scr.active || s_scr.local) continue;
        if (p->scr_state != LMS_SCR_SENDING) continue;
        if (now - p->scr_sent_at < UPD_CHUNK_TIMEOUT_MS) continue;

        if (p->scr_try >= UPD_CHUNK_RETRY) {
            p->scr_state = LMS_SCR_FAILED;
            p->scr_done_at = now;
            util_utf8_copy(p->scr_info, sizeof(p->scr_info), "传输超时");
            t.ver++;
            continue;
        }
        p->scr_try++;
        scr_send_chunk_locked(p, true);
    }
}

void lms_teacher_script_stats(int* pending, int* ready, int* running,
                              int* done, int* failed, int* skipped) {
    int a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;

    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || !p->online) continue;
        switch (p->scr_state) {
        case LMS_SCR_QUEUED:
        case LMS_SCR_SENDING:  a++; break;
        case LMS_SCR_READY:    b++; break;
        case LMS_SCR_RUNNING:  c++; break;
        case LMS_SCR_DONE:     d++; break;
        case LMS_SCR_FAILED:   e++; break;
        case LMS_SCR_SKIPPED:  f++; break;
        default: break;
        }
    }
    LeaveCriticalSection(&t.cs);

    if (pending) *pending = a;
    if (ready)   *ready = b;
    if (running) *running = c;
    if (done)    *done = d;
    if (failed)  *failed = e;
    if (skipped) *skipped = f;
}

/* ---- 批量重启 / 关机 ---- */

/* 回执超时 30 秒：正常情况学生端收到就回，留足余量是照顾卡在忙等待的机器。
   回来超时 5 分钟：整机重启要关机、POST、进系统、拉起托盘，机房老机器
   开机慢；重启后又没人登录的话本来就回不来，那时候要如实标失败。 */
#define REBOOT_ACK_TIMEOUT_MS   30000
#define REBOOT_BACK_TIMEOUT_MS  300000
/* 结果保留 5 分钟：够老师看清这一批的结果，过后自动回到"—"，
   免得一周后界面上还挂着"已重启"，分不清是哪一次。 */
#define REBOOT_KEEP_MS          300000

/* 唤醒窗口 3 分钟：没有回执可等，只能等机器自己发 HELLO。
   开机要过 POST、进系统、拉起托盘（机房老机器慢），给短了全是误判失败。 */
#define WOL_BACK_TIMEOUT_MS     180000

/* 错峰：按 IP 尾数散 0~5 秒。几十台同时退线重连会把教师端的单线程 accept
   打满；把延迟放在学生端执行，比在教师端做分批状态机简单得多。 */
static int reboot_delay_for(const char* ip) {
    const char* dot = strrchr(ip ? ip : "", '.');
    int last = dot ? atoi(dot + 1) : 0;
    if (last < 0) last = 0;
    return last % 6;
}

static void handle_power_ack(lms_peer_t* p, const char* payload, int kind) {
    int ok = lms_msg_get_int(payload, "ok", 0);
    char reason[64] = "";
    lms_msg_get(payload, "reason", reason, sizeof(reason));

    EnterCriticalSection(&t.cs);
    if (p->reboot_state == LMS_RB_SENT || p->reboot_state == LMS_RB_ACKED) {
        if (ok) {
            p->reboot_at = GetTickCount();
            if (kind == LMS_PWR_SHUTDOWN) {
                /* 关机的终点就是这台机器不在了：学生说"收到并已执行"即完成，
                   不能再等它回来——它本来就不会回来。 */
                p->reboot_state = LMS_RB_DONE;
                util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "已关机");
            } else {
                p->reboot_state = LMS_RB_ACKED;
                util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "正在重启");
            }
        } else {
            p->reboot_state = LMS_RB_FAILED;
            p->reboot_at = GetTickCount();
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info),
                           reason[0] ? reason : (kind == LMS_PWR_SHUTDOWN
                                                 ? "学生端拒绝关机" : "学生端拒绝"));
        }
        t.ver++;
    }
    LeaveCriticalSection(&t.cs);
    LOG_INFO("%s: %s ack ok=%d %s", kind == LMS_PWR_SHUTDOWN ? "shutdown" : "reboot",
             p->ip, ok, reason);
}

static void reboot_tick_locked(void) {
    DWORD now = GetTickCount();
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;

        /* 结果过期：不主动清的话，"已重启"会一直挂着，看起来像刚成功 */
        if (p->reboot_state == LMS_RB_DONE || p->reboot_state == LMS_RB_FAILED ||
            p->reboot_state == LMS_RB_SKIPPED) {
            if (p->reboot_at && now - p->reboot_at > REBOOT_KEEP_MS) {
                p->reboot_state = LMS_RB_IDLE;
                p->power_kind = LMS_PWR_REBOOT;
                p->reboot_info[0] = '\0';
                t.ver++;
            }
            continue;
        }

        if (p->reboot_state != LMS_RB_SENT && p->reboot_state != LMS_RB_ACKED) continue;

        /* 唤醒没有 ACK，等的是"机器自己连上来"，窗口比回执长得多 */
        DWORD lim;
        if (p->power_kind == LMS_PWR_WOL)
            lim = WOL_BACK_TIMEOUT_MS;
        else
            lim = (p->reboot_state == LMS_RB_SENT)
                  ? REBOOT_ACK_TIMEOUT_MS : REBOOT_BACK_TIMEOUT_MS;
        if (now - p->reboot_at <= lim) continue;

        const char* why;
        if (p->power_kind == LMS_PWR_WOL)
            why = "唤醒后没上线";
        else
            why = (p->reboot_state == LMS_RB_SENT) ? "没收到确认" : "重启后没回来";
        p->reboot_state = LMS_RB_FAILED;
        util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), why);
        t.ver++;
        LOG_WARN("%s: %s timeout (%s)",
                 p->power_kind == LMS_PWR_WOL ? "wol" : "reboot", p->ip, why);
    }
}

/* 重启和关机只差三处：能力位、报文类型、ack 成功之后怎么判定（见
   handle_power_ack）。"清上一批结果 / 判在线 / 计台数"这些都一样，
   所以共用一份实现，免得两条线日后各改各的、行为慢慢漂开。 */
static int power_send(const char** ips, int n, bool all, int kind) {
    if (!t.th) return 0;

    const bool sd = (kind == LMS_PWR_SHUTDOWN);
    const char* cap  = sd ? LMS_CAP_SHUTDOWN_OS : LMS_CAP_REBOOT_OS;
    const char* type = sd ? LMS_T_SHUTDOWN_OS   : LMS_T_REBOOT_OS;

    EnterCriticalSection(&t.cs);

    /* 签到进行中整体拒绝：重启/关机都会打断学生正在用的机器，签到也就废了 */
    if (t.attend_active) { LeaveCriticalSection(&t.cs); return -2; }

    /* 关机/重启前把 MAC 补进 peer：这两下之后机器就离线了，
       想再唤醒只能靠现在抓住的 ARP 缓存。老客户端不上报 mac，这一步是唯一窗口。 */
    wol_fill_macs_locked();

    /* 新一批动作开始前把上一批的"已完成/失败/跳过"清掉。
       不清的话，这次没被选中的机器会一直挂着上次的"已重启"，
       看起来像是这次重启成功了，实际这台机器根本没收到指令。 */
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;
        if (p->reboot_state == LMS_RB_SENT || p->reboot_state == LMS_RB_ACKED) continue;
        p->reboot_state = LMS_RB_IDLE;
        p->power_kind = LMS_PWR_REBOOT;
        p->reboot_info[0] = '\0';
    }

    int cnt = 0;
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;

        /* all 只算在线机器；选中的目标不管在线与否都要处理，
           离线的明确标出来，别让它留空白。 */
        bool target = all ? p->online : target_match(p, ips, n);
        if (!target) continue;

        if (!p->online) {
            p->reboot_state = LMS_RB_SKIPPED;
            p->power_kind = kind;
            p->reboot_at = GetTickCount();
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "离线未执行");
            t.ver++;
            continue;
        }

        /* 未授权（老客户端/空密钥/ AUTH 未验毕）：关机重启是高危指令，
           必须 authed 才下发。标 SKIPPED 并写明原因。 */
        if (!p->authed) {
            p->reboot_state = LMS_RB_SKIPPED;
            p->power_kind = kind;
            p->reboot_at = GetTickCount();
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "未授权：需新版客户端并配置共享密钥");
            t.ver++;
            continue;
        }

        /* 缺对应能力位：静默跳过，不算失败、不弹提示。
           老客户端只会"重启自己"或干脆不认识关机，必须先批量更新升一轮。 */
        if (!strstr(p->caps, cap)) {
            p->reboot_state = LMS_RB_SKIPPED;
            p->power_kind = kind;
            p->reboot_at = GetTickCount();
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "客户端过旧");
            t.ver++;
            continue;
        }

        lms_msg_t m;
        lms_msg_init(&m, type);
        lms_msg_add_int(&m, "delay", reboot_delay_for(p->ip));
        peer_enqueue(p, m.b.p, m.b.len);
        lms_msg_free(&m);

        p->reboot_state = LMS_RB_SENT;
        p->power_kind = kind;
        p->reboot_boot = p->boot;
        p->reboot_sysboot = p->sysboot;
        p->reboot_at = GetTickCount();
        util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "已下发");
        cnt++;
    }

    t.ver++;
    LeaveCriticalSection(&t.cs);

    LOG_INFO("%s: sent to %d student(s)", sd ? "shutdown" : "reboot", cnt);
    return cnt;
}

int lms_teacher_reboot(const char** ips, int n, bool all) {
    return power_send(ips, n, all, LMS_PWR_REBOOT);
}

int lms_teacher_shutdown(const char** ips, int n, bool all) {
    return power_send(ips, n, all, LMS_PWR_SHUTDOWN);
}

/* 按 power_kind 分账：重启的机器不该出现在"已关机"里，反之亦然。 */
static void power_stats(int kind, int* pending, int* done, int* failed, int* skipped) {
    int a = 0, b = 0, c = 0, d = 0;

    EnterCriticalSection(&t.cs);
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used || p->power_kind != kind) continue;
        switch (p->reboot_state) {
        case LMS_RB_SENT:
        case LMS_RB_ACKED:  a++; break;
        case LMS_RB_DONE:   b++; break;
        case LMS_RB_FAILED: c++; break;
        case LMS_RB_SKIPPED:d++; break;
        default: break;
        }
    }
    LeaveCriticalSection(&t.cs);

    if (pending) *pending = a;
    if (done)    *done = b;
    if (failed)  *failed = c;
    if (skipped) *skipped = d;
}

void lms_teacher_reboot_stats(int* pending, int* done, int* failed, int* skipped) {
    power_stats(LMS_PWR_REBOOT, pending, done, failed, skipped);
}

void lms_teacher_shutdown_stats(int* pending, int* done, int* failed, int* skipped) {
    power_stats(LMS_PWR_SHUTDOWN, pending, done, failed, skipped);
}

/* ---- 远程唤醒（Wake-on-LAN） ----
   和重启/关机不是一个模型：那两个是"发指令 → 学生端执行 → 回执"，
   唤醒是教师端直接往广播域里扔魔术包，学生端**此时是关着的**，根本没有对端。
   所以这里没有新报文类型，也没有 ACK；判成功只能等它自己连上来。 */

/* 6 字节 MAC 文本 → 102 字节魔术包（6×FF + 16 次重复）。
   兼容 "AA-BB-CC-DD-EE-FF" / 冒号 / 无分隔符三种写法。返回包长，失败 0。 */
static int wol_packet(const char* mac, unsigned char* pkt, int cap) {
    if (!mac || !mac[0] || cap < 102) return 0;

    unsigned v[6] = { 0, 0, 0, 0, 0, 0 };
    if (sscanf(mac, "%x-%x-%x-%x-%x-%x",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        char hex[16] = "";
        int j = 0;
        for (int i = 0; mac[i] && j < 12; i++) {
            char c = mac[i];
            if (c == '-' || c == ':' || c == ' ' || c == '.') continue;
            hex[j++] = c;
        }
        hex[j] = '\0';
        if (j != 12) return 0;
        for (int i = 0; i < 6; i++) {
            unsigned x = 0;
            if (sscanf(hex + i * 2, "%2x", &x) != 1) return 0;
            v[i] = x;
        }
    }
    for (int i = 0; i < 6; i++) if (v[i] > 0xFF) return 0;

    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 6; k++)
            pkt[6 + i * 6 + k] = (unsigned char)v[k];
    return 102;
}

/* 广播地址：按主网卡前缀算定向广播（192.168.1.255）。
   拿不到前缀就退回受限广播 255.255.255.255——两者都只在本地广播域有效，
   跨 VLAN 必须靠交换机或中继，代码这边无解。 */
static void wol_broadcast_addr(char* out, int cap) {
    strncpy(out, "255.255.255.255", cap - 1);
    out[cap - 1] = '\0';

    char ip[46] = "";
    unsigned prefix = 0;
    if (!local_ip_prefix(ip, sizeof(ip), &prefix)) return;
    if (prefix == 0 || prefix > 30) return;   /* /31 /32 没有广播地址 */

    unsigned a[4] = { 0, 0, 0, 0 };
    if (sscanf(ip, "%u.%u.%u.%u", &a[0], &a[1], &a[2], &a[3]) != 4) return;
    unsigned hip = (a[0] << 24) | (a[1] << 16) | (a[2] << 8) | a[3];
    unsigned mask = 0xFFFFFFFFu << (32 - prefix);
    unsigned bcast = hip | ~mask;
    _snprintf(out, cap, "%u.%u.%u.%u",
              (bcast >> 24) & 0xFF, (bcast >> 16) & 0xFF,
              (bcast >> 8) & 0xFF, bcast & 0xFF);
    out[cap - 1] = '\0';
}

/* 发一台的魔术包：9 和 7 两个端口各发 3 遍。UDP 不保证送达，
   多打几遍是最便宜的重传，反正包只有 102 字节。返回成功发出的次数。 */
static int wol_send_mac(const char* mac, const char* bcast) {
    unsigned char pkt[102];
    if (wol_packet(mac, pkt, sizeof(pkt)) <= 0) return 0;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char*)&on, sizeof(on));

    static const unsigned short ports[2] = { 9, 7 };
    struct sockaddr_in to;
    int sent = 0;
    for (int p = 0; p < 2; p++) {
        ZeroMemory(&to, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(ports[p]);
        to.sin_addr.s_addr = inet_addr(bcast);
        for (int k = 0; k < 3; k++)
            if (sendto(s, (const char*)pkt, 102, 0,
                       (SOCKADDR*)&to, sizeof(to)) == 102)
                sent++;
    }
    closesocket(s);
    return sent;
}

/* 从邻居表里查某个 IP 的 MAC。用老接口 GetIpNetTable（NT4 起就有），
   不用 GetIpNetTable2——后者在 WINVER=0x0601 的头文件条件下不保证可见。 */
static bool mac_from_table(const MIB_IPNETTABLE* tbl, const char* ip,
                           char* out, int cap) {
    if (!tbl || !ip || !ip[0] || cap <= 0) return false;
    out[0] = '\0';

    DWORD want = inet_addr(ip);
    for (DWORD i = 0; i < tbl->dwNumEntries; i++) {
        const MIB_IPNETROW* r = &tbl->table[i];
        if (r->dwAddr != want) continue;
        if (r->dwPhysAddrLen != 6) return false;   /* 环回/隧道之类的空表项 */
        _snprintf(out, cap, "%02X-%02X-%02X-%02X-%02X-%02X",
                  r->bPhysAddr[0], r->bPhysAddr[1], r->bPhysAddr[2],
                  r->bPhysAddr[3], r->bPhysAddr[4], r->bPhysAddr[5]);
        out[cap - 1] = '\0';
        return true;
    }
    return false;
}

/* 拉一次全表。调用方负责 free。 */
static MIB_IPNETTABLE* wol_fetch_neighbors(void) {
    DWORD size = 0;
    if (GetIpNetTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER || size == 0)
        return NULL;
    MIB_IPNETTABLE* tbl = (MIB_IPNETTABLE*)malloc(size);
    if (!tbl) return NULL;
    if (GetIpNetTable(tbl, &size, FALSE) != NO_ERROR) { free(tbl); return NULL; }
    return tbl;
}

/* 调用方必须持 t.cs。一次枚举表、把每台 peer 的 MAC 对齐到邻居表。
   老客户端不上报 mac，只能靠这里补；刚关机的机器也只能趁 ARP 缓存没过期时抓。
   注意这里**不是**"缺了才补"：邻居表里的 MAC 才是这个 IP 在当前网段上的
   真实二层地址，和 HELLO 上报的不一致时一律以它为准——多网卡机器（Hyper-V /
   WSL / VMware 的虚拟网卡）会把虚拟网卡的 MAC 报上来，魔术包打到那个地址上
   永远叫不醒机器，这正是"同一批机器有的能唤醒、有的不能"的典型原因。 */
static void wol_fill_macs_locked(void) {
    MIB_IPNETTABLE* tbl = wol_fetch_neighbors();

    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;

        char mac[LMS_MAC_STR_LEN] = "";
        if (tbl) mac_from_table(tbl, p->ip, mac, sizeof(mac));
        if (!mac[0]) continue;      /* 没缓存：保留 HELLO 上报的，总比没有强 */

        if (p->mac[0] && strcmp(p->mac, mac) != 0)
            LOG_WARN("wol: %s mac mismatch, hello=%s arp=%s, use arp",
                     p->ip, p->mac, mac);

        strncpy(p->mac, mac, sizeof(p->mac) - 1);
        p->mac[sizeof(p->mac) - 1] = '\0';
    }
    if (tbl) free(tbl);
}

void lms_teacher_capture_macs(void) {
    if (!t.th) return;
    EnterCriticalSection(&t.cs);
    wol_fill_macs_locked();
    LeaveCriticalSection(&t.cs);
}

/* 批量唤醒。目标和 MAC 都由调用方给（设备表里存着，教师端重启后也在），
   这样"昨天关的机、今天一开程序就想叫醒"也能成立——不依赖本进程见过它。
   ips/macs 一一对应，mac 为空时会再尝试从邻居表补。
   在线的机器直接跳过（正在跑，唤醒没意义）；签到不做拦截（机器本来就关着）。
   返回实际发出广播的台数。 */
int lms_teacher_wol(const char* const* ips, const char* const* macs, int n) {
    if (!t.th || n <= 0) return 0;

    EnterCriticalSection(&t.cs);

    /* 上一批的结果该清了，但还在等上线的（SENT/唤醒）保留：
       刚发的唤醒不能被这一次自己清成"—"。 */
    for (int i = 0; i < LMS_MAX_PEERS; i++) {
        lms_peer_t* p = &t.peers[i];
        if (!p->used) continue;
        if (p->reboot_state == LMS_RB_SENT) continue;
        p->reboot_state = LMS_RB_IDLE;
        p->power_kind = LMS_PWR_REBOOT;
        p->reboot_info[0] = '\0';
    }

    wol_fill_macs_locked();

    char bcast[46];
    wol_broadcast_addr(bcast, sizeof(bcast));

    int cnt = 0;
    for (int i = 0; i < n; i++) {
        const char* ip = ips ? ips[i] : NULL;
        const char* mac = macs ? macs[i] : NULL;
        if (!ip || !ip[0]) continue;

        /* 找这台机器在本次运行里的槽位（可能没有：教师端重启过、它还没上线） */
        lms_peer_t* p = NULL;
        for (int k = 0; k < LMS_MAX_PEERS; k++) {
            if (t.peers[k].used && strcmp(t.peers[k].ip, ip) == 0) { p = &t.peers[k]; break; }
        }

        if (p && p->online) continue;                 /* 正在跑，别打扰 */

        char m[LMS_MAC_STR_LEN] = "";
        /* 优先级：本进程刚用邻居表校正过的 peer.mac > 调用方传进来的设备表记录。
           设备表里的 MAC 可能是上一轮从错误网卡（虚拟网卡）学来的，
           而邻居表反映的是这个 IP 此刻真实的二层地址。 */
        if (p && p->mac[0]) util_utf8_copy(m, sizeof(m), p->mac);
        else if (mac && mac[0]) util_utf8_copy(m, sizeof(m), mac);

        if (!m[0]) {
            if (p) {
                p->reboot_state = LMS_RB_SKIPPED;
                p->power_kind = LMS_PWR_WOL;
                p->reboot_at = GetTickCount();
                util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "缺 MAC");
                t.ver++;
            }
            LOG_WARN("wol: %s has no mac, skipped", ip);
            continue;
        }

        int sent = wol_send_mac(m, bcast);
        if (sent <= 0) {
            if (p) {
                p->reboot_state = LMS_RB_FAILED;
                p->power_kind = LMS_PWR_WOL;
                p->reboot_at = GetTickCount();
                util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "广播发送失败");
                t.ver++;
            }
            LOG_WARN("wol: %s mac %s sendto failed", ip, m);
            continue;
        }
        /* 一行一台，排查时直接看这个：发出去了还是没发出去，用的哪个 MAC */
        LOG_INFO("wol: %s mac %s sent=%d via %s", ip, m, sent, bcast);

        if (p) {
            p->reboot_state = LMS_RB_SENT;
            p->power_kind = LMS_PWR_WOL;
            p->reboot_at = GetTickCount();
            util_utf8_copy(p->reboot_info, sizeof(p->reboot_info), "已发唤醒");
            if (!p->mac[0]) util_utf8_copy(p->mac, sizeof(p->mac), m);
            t.ver++;
        }
        cnt++;
    }

    LeaveCriticalSection(&t.cs);

    LOG_INFO("wol: magic packets sent to %d of %d host(s) via %s", cnt, n, bcast);
    return cnt;
}

void lms_teacher_wol_stats(int* pending, int* done, int* failed, int* skipped) {
    power_stats(LMS_PWR_WOL, pending, done, failed, skipped);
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

    save_cur_class();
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

/* 追加：先拿现有名单，再按 (班级,学号) 或 (班级,IP) 去重后接在后面。
   跨班同 IP 是正常的（机位复用），所以判重必须带班级。 */
static bool roster_append_rows(lms_roster_row_t* add, int addN,
                               int* outAdded, int* outSkipped,
                               char* err, int errcap) {
    lms_roster_row_t* all = (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*all));
    if (!all) {
        free(add);
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }

    int n = lms_teacher_roster_snapshot(all, LMS_MAX_ROSTER);
    if (n < 0) n = 0;
    int before = n;
    int added = 0, skipped = 0;

    for (int i = 0; i < addN; i++) {
        const lms_roster_row_t* r = &add[i];
        bool dup = false;
        for (int k = 0; k < n; k++) {
            if (strcmp(all[k].cls, r->cls) != 0) continue;
            if ((r->sid[0] && strcmp(all[k].sid, r->sid) == 0) ||
                (r->ip[0] && strcmp(all[k].ip, r->ip) == 0)) {
                dup = true;
                break;
            }
        }
        if (dup) { skipped++; continue; }
        if (n >= LMS_MAX_ROSTER) { skipped++; continue; }
        all[n++] = *r;
        added++;
    }
    free(add);

    if (added == 0) {
        free(all);
        if (err) _snprintf(err, errcap,
            "没有新增的学生：%d 条都已在名单里（班级/学号或 IP 重复）", skipped);
        return false;
    }

    if (!roster_commit(all, n, "(append)", err, errcap)) return false;

    if (outAdded)   *outAdded = added;
    if (outSkipped) *outSkipped = skipped;
    set_event("追加 %d 人（跳过重复 %d 人），共 %d 人", added, skipped, n);
    LOG_INFO("lms-teacher: roster append +%d (skip %d), %d -> %d",
             added, skipped, before, n);
    return true;
}

bool lms_teacher_roster_load_mode(const char* path, bool append,
                                  int* added, int* skipped,
                                  char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (added) *added = 0;
    if (skipped) *skipped = 0;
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

    if (append) return roster_append_rows(tmp, n, added, skipped, err, errcap);

    bool ok = roster_commit(tmp, n, path, err, errcap);
    if (ok && added) *added = n;
    return ok;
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

bool lms_teacher_roster_paste_mode(bool append, int* added, int* skipped,
                                   char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (added) *added = 0;
    if (skipped) *skipped = 0;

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

    if (append) return roster_append_rows(tmp, n, added, skipped, err, errcap);

    bool ok = roster_commit(tmp, n, "(clipboard)", err, errcap);
    if (ok && added) *added = n;
    return ok;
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
        if (!p->used) continue;

        /* 本班的人先清空上一次的签到结果，不管现在在不在线。
           不清的话，上一次已签、这一次没开机的人，导出时还会是"已签到"。
           离线机器只重置状态，等它连上来由 HELLO 补发签到卡片。 */
        if (p->in_roster && strcmp(p->cls, cls) == 0) {
            p->checkin = LMS_CK_NONE;
            p->checkin_wall = 0;
            p->checkin_sent = false;
            if (p->online) { send_checkin_start(p); locked++; }
            continue;
        }
        if (!p->online) continue;
        if (!p->in_roster) {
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

    save_cur_class();      /* 开始签到等于认定了这个班，重启后还是它 */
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
        if (!p->used) continue;
        /* 这场签到覆盖到的人：本班的全体（含没连上来的），
           以及已经发过卡片的。没来的人要记缺勤，不能停在"未签到"。 */
        bool mine = p->in_roster && strcmp(p->cls, t.attend_cls) == 0;
        if (!mine && !p->checkin_sent) continue;
        if (p->checkin == LMS_CK_NONE) { p->checkin = LMS_CK_ABSENT; absent++; }
        if (p->online && p->checkin_sent) {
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

/* 签到明细。规则与导出保持一致：学号优先、IP 兜底；签到已结束还找不到
   连接的人记缺席。未签到 = 名单里有、这一场还没点。 */
int lms_teacher_attend_rows(lms_attend_row_t* out, int cap,
                            int* signed_n, int* pending_n, int* absent_n) {
    int n = 0, sg = 0, pd = 0, ab = 0;

    EnterCriticalSection(&t.cs);
    for (int i = 0; i < t.roster_n; i++) {
        const lms_roster_row_t* r = &t.roster[i];
        if (!t.attend_cls[0] || strcmp(r->cls, t.attend_cls) != 0) continue;

        int state = LMS_CK_NONE;
        int online = 0;
        time_t wall = 0;
        bool found = false;

        for (int k = 0; k < LMS_MAX_PEERS; k++) {
            lms_peer_t* p = &t.peers[k];
            if (!p->used) continue;
            bool same = (r->sid[0] && p->sid[0] && strcmp(r->sid, p->sid) == 0) ||
                        (r->ip[0] && p->ip[0] && strcmp(r->ip, p->ip) == 0);
            if (!same) continue;
            state = p->checkin;
            online = p->online ? 1 : 0;
            wall = p->checkin_wall;
            found = true;
            break;
        }
        if (!found && t.attend_finished) state = LMS_CK_ABSENT;

        if (state == LMS_CK_DONE) sg++;
        else if (state == LMS_CK_ABSENT) ab++;
        else pd++;

        if (out && n < cap) {
            lms_attend_row_t* o = &out[n];
            memset(o, 0, sizeof(*o));
            util_utf8_copy(o->name, sizeof(o->name), r->name);
            util_utf8_copy(o->sid,  sizeof(o->sid),  r->sid);
            util_utf8_copy(o->seat, sizeof(o->seat), r->seat);
            util_utf8_copy(o->ip,   sizeof(o->ip),   r->ip);
            o->state = state;
            o->online = online;
            if (state == LMS_CK_DONE && wall > 0) {
                struct tm tmv;
                localtime_s(&tmv, &wall);
                _snprintf(o->at, sizeof(o->at), "%02d:%02d:%02d",
                          tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
                o->at[sizeof(o->at) - 1] = '\0';
            }
        }
        n++;
    }
    LeaveCriticalSection(&t.cs);

    if (signed_n)  *signed_n = sg;
    if (pending_n) *pending_n = pd;
    if (absent_n)  *absent_n = ab;
    return n;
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

/* 虚拟/临时网卡：VMware、VirtualBox、Hyper-V、VPN、蓝牙个人热点……
   教师机装了这些后，"第一块网卡"经常是它们，把这种地址推给全班等于全班失联。 */
static bool wcs_has_ic(const WCHAR* s, const WCHAR* needle) {
    if (!s || !needle) return false;
    size_t nl = wcslen(needle);
    for (const WCHAR* p = s; *p; p++) {
        size_t i = 0;
        for (; i < nl && p[i]; i++) {
            WCHAR a = p[i], b = needle[i];
            if (a >= L'A' && a <= L'Z') a = (WCHAR)(a - L'A' + L'a');
            if (b >= L'A' && b <= L'Z') b = (WCHAR)(b - L'A' + L'a');
            if (a != b) break;
        }
        if (i == nl) return true;
    }
    return false;
}

static bool adapter_is_virtual(IP_ADAPTER_ADDRESSES* aa) {
    static const WCHAR* kw[] = {
        L"vmware", L"virtualbox", L"hyper-v", L"virtual", L"tap-", L"tun",
        L"vpn", L"loopback", L"bluetooth", L"wi-fi direct", L"docker",
        L"wsl", L"npcap", L"wan miniport", L"zerotier", L"tailscale", L"npcap"
    };
    if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK) return true;
    for (int i = 0; i < (int)(sizeof(kw) / sizeof(kw[0])); i++)
        if (wcs_has_ic(aa->Description, kw[i])) return true;
    return false;
}

/* 取本机对外 IPv4，顺带带回这块网卡的子网前缀长度（算广播地址用）。 */
static bool local_ip_prefix(char* out, int cap, unsigned* prefix) {
    out[0] = '\0';
    if (prefix) *prefix = 0;
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES* buf = NULL;
    for (int tries = 0; tries < 3; tries++) {
        buf = (IP_ADAPTER_ADDRESSES*)malloc(size);
        if (!buf) return false;
        ULONG rc = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            NULL, buf, &size);
        if (rc == ERROR_SUCCESS) break;
        free(buf);
        buf = NULL;
        if (rc != ERROR_BUFFER_OVERFLOW) return false;
        size += 16 * 1024;
    }
    if (!buf) return false;

    /* 有线 > 无线 > 其它；虚拟网卡一律不选 */
    int bestRank = 99;
    for (IP_ADAPTER_ADDRESSES* aa = buf; aa; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        if (adapter_is_virtual(aa)) continue;
        int rank = (aa->IfType == IF_TYPE_ETHERNET_CSMACD) ? 0
                 : (aa->IfType == IF_TYPE_IEEE80211)       ? 1 : 2;
        if (rank >= bestRank) continue;

        for (IP_ADAPTER_UNICAST_ADDRESS* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            struct sockaddr_in* sin = (struct sockaddr_in*)ua->Address.lpSockaddr;
            unsigned char* b = (unsigned char*)&sin->sin_addr.S_un.S_addr;
            if (b[0] == 127 || b[0] == 0) continue;
            if (b[0] == 169 && b[1] == 254) continue;
            _snprintf(out, cap, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            out[cap - 1] = '\0';
            if (prefix) *prefix = ua->OnLinkPrefixLength;
            bestRank = rank;
            break;
        }
    }
    free(buf);
    return out[0] != '\0';
}

int lms_teacher_local_ip(char* out, int cap) {
    return local_ip_prefix(out, cap, NULL) ? 1 : 0;
}
