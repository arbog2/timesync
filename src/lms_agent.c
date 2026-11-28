#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_agent.h"
#include "lms_net.h"
#include "lms_guard.h"
#include "util.h"
#include "cguard.h"
#include "watermark.h"
#include "netguard.h"

#define AGENT_RETRY_MIN  3000
#define AGENT_RETRY_MAX  30000

static struct {
    HWND        hwnd;
    HINSTANCE   hInst;
    config_t*   cfg;
    task_state_t* st;
    char        cfgPath[MAX_PATH];

    SOCKET      s;
    bool        connected;
    CRITICAL_SECTION cs;
    bool        csInit;

    lms_buf_t   in;
    lms_buf_t   out;

    HANDLE      th;
    volatile LONG stop;

    DWORD       lastRx;
    DWORD       nextRetry;
    DWORD       retryMs;

    unsigned    recent[LMS_ACK_KEEP];
    int         recentN;

    char        myHost[64];
    char        myUser[64];
    char        myIp[46];
    char        myIps[256];

    volatile LONG reconnectSeq;

    bool        inCheckin;
    char        ckSid[32];
    char        ckName[32];
    char        ckCls[32];
} a;

static char s_payload[LMS_MAX_FRAME + 1];

static void copy_cfg(config_t* out) {
    util_state_lock();
    *out = *a.cfg;
    util_state_unlock();
}

static void a2u(const char* in, char* out, int cap) {
    out[0] = '\0';
    if (!in) return;
    WCHAR w[256] = L"";
    if (MultiByteToWideChar(CP_ACP, 0, in, -1, w, 256) <= 0) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

static void collect_ips(char* first, int cap1, char* all, int cap2) {
    first[0] = '\0';
    all[0] = '\0';

    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES* buf = NULL;
    for (int tries = 0; tries < 3; tries++) {
        buf = (IP_ADAPTER_ADDRESSES*)malloc(size);
        if (!buf) return;
        ULONG rc = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            NULL, buf, &size);
        if (rc == ERROR_SUCCESS) break;
        free(buf);
        buf = NULL;
        if (rc != ERROR_BUFFER_OVERFLOW) return;
        size += 16 * 1024;
    }
    if (!buf) return;

    for (IP_ADAPTER_ADDRESSES* aa = buf; aa; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        for (IP_ADAPTER_UNICAST_ADDRESS* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            struct sockaddr_in* sin = (struct sockaddr_in*)ua->Address.lpSockaddr;
            unsigned char* b = (unsigned char*)&sin->sin_addr.S_un.S_addr;
            if (b[0] == 127 || b[0] == 0) continue;
            if (b[0] == 169 && b[1] == 254) continue;

            char ip[46];
            _snprintf(ip, sizeof(ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            ip[sizeof(ip) - 1] = '\0';
            if (!first[0]) {
                strncpy(first, ip, cap1 - 1);
                first[cap1 - 1] = '\0';
            }
            if (strlen(all) + 1 < (size_t)cap2) {
                if (all[0]) strncat(all, ",", (size_t)cap2 - strlen(all) - 1);
                strncat(all, ip, (size_t)cap2 - strlen(all) - 1);
            }
        }
    }
    free(buf);
}

static void refresh_identity(void) {
    char tmp[128] = "";
    DWORD n = sizeof(tmp);
    if (GetComputerNameA(tmp, &n)) a2u(tmp, a.myHost, sizeof(a.myHost));
    tmp[0] = '\0'; n = sizeof(tmp);
    if (GetUserNameA(tmp, &n)) a2u(tmp, a.myUser, sizeof(a.myUser));
    collect_ips(a.myIp, sizeof(a.myIp), a.myIps, sizeof(a.myIps));
}

/* ------------------------------------------------------------------ */
/* 收发                                                                */
/* ------------------------------------------------------------------ */

static void send_payload(const char* payload, int len) {
    EnterCriticalSection(&a.cs);
    if (a.connected && a.s != INVALID_SOCKET && payload && len > 0) {
        if (lms_frame_push(&a.out, payload, len)) {
            if (lms_send_buf(a.s, &a.out) < 0)
                LOG_WARN("lms: send failed err=%d", WSAGetLastError());
        }
    }
    LeaveCriticalSection(&a.cs);
}

static void send_msg(lms_msg_t* m) {
    send_payload(m->b.p, m->b.len);
}

static void schedule_retry(const char* why) {
    DWORD backoff = a.retryMs ? a.retryMs : AGENT_RETRY_MIN;
    a.nextRetry = GetTickCount() + backoff;
    a.retryMs = backoff * 2;
    if (a.retryMs > AGENT_RETRY_MAX) a.retryMs = AGENT_RETRY_MAX;
    if (why) LOG_WARN("lms: %s, retry in %lu ms", why, (unsigned long)backoff);
}

static void disconnect(const char* why) {
    EnterCriticalSection(&a.cs);
    if (a.s != INVALID_SOCKET) closesocket(a.s);
    a.s = INVALID_SOCKET;
    a.connected = false;
    lms_buf_clear(&a.in);
    lms_buf_clear(&a.out);
    LeaveCriticalSection(&a.cs);
    schedule_retry(why);
}

static void remember_ack(unsigned int id) {
    if (!id) return;
    for (int i = 0; i < a.recentN; i++)
        if (a.recent[i] == id) return;
    if (a.recentN < LMS_ACK_KEEP) a.recent[a.recentN++] = id;
    else {
        for (int i = 1; i < LMS_ACK_KEEP; i++) a.recent[i - 1] = a.recent[i];
        a.recent[LMS_ACK_KEEP - 1] = id;
    }
}

static bool seen_ack(unsigned int id) {
    for (int i = 0; i < a.recentN; i++)
        if (a.recent[i] == id) return true;
    return false;
}

void lms_agent_ack(unsigned int id) {
    if (!id) return;
    remember_ack(id);
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG_ACK);
    lms_msg_add_int(&m, "id", (long long)id);
    lms_msg_add(&m, "state", "confirmed");
    send_msg(&m);
    lms_msg_free(&m);
}

void lms_agent_checkin_req(void) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_CHECKIN_REQ);
    lms_msg_add(&m, "sid", a.ckSid);
    lms_msg_add(&m, "cls", a.ckCls);
    lms_msg_add(&m, "ip", a.myIp);
    send_msg(&m);
    lms_msg_free(&m);
    LOG_INFO("lms: checkin requested (sid=%s cls=%s)", a.ckSid, a.ckCls);
}

bool lms_agent_in_checkin(void) { return a.inCheckin; }
bool lms_agent_connected(void) { return a.connected; }

void lms_agent_reconnect(void) {
    if (!a.csInit) return;
    EnterCriticalSection(&a.cs);
    if (a.s != INVALID_SOCKET) closesocket(a.s);
    a.s = INVALID_SOCKET;
    a.connected = false;
    lms_buf_clear(&a.in);
    lms_buf_clear(&a.out);
    a.nextRetry = 0;
    a.retryMs = AGENT_RETRY_MIN;
    LeaveCriticalSection(&a.cs);
    InterlockedIncrement(&a.reconnectSeq);
    LOG_INFO("lms: reconnect requested");
}

void lms_agent_identity(char* host, int hcap, char* ip, int icap) {
    if (host && hcap > 0) host[0] = '\0';
    if (ip && icap > 0) ip[0] = '\0';
    if (!a.csInit) return;
    EnterCriticalSection(&a.cs);
    if (host && hcap > 0) {
        strncpy(host, a.myHost, (size_t)hcap - 1);
        host[hcap - 1] = '\0';
    }
    if (ip && icap > 0) {
        strncpy(ip, a.myIp, (size_t)icap - 1);
        ip[icap - 1] = '\0';
    }
    LeaveCriticalSection(&a.cs);
}

void lms_agent_ack_result(const char* type, bool ok, const char* err) {
    lms_msg_t m;
    lms_msg_init(&m, type);
    lms_msg_add_int(&m, "ver", LMS_PROTO_VER);
    lms_msg_add_int(&m, "ok", ok ? 1 : 0);
    lms_msg_add(&m, "err", err ? err : "");
    send_msg(&m);
    lms_msg_free(&m);
}

/* ------------------------------------------------------------------ */
/* 配置下发                                                            */
/* ------------------------------------------------------------------ */

static void set_err(char* err, int cap, const char* fmt) {
    if (err && cap && !err[0]) _snprintf(err, cap, "%s", fmt);
}

static bool parse_bool(const char* v, bool* out) {
    if (_stricmp(v, "true") == 0 || strcmp(v, "1") == 0) { *out = true; return true; }
    if (_stricmp(v, "false") == 0 || strcmp(v, "0") == 0) { *out = false; return true; }
    return false;
}

static void apply_str(const char* p, const char* key, char* dst, int cap,
                      int* changed, char* err) {
    char v[512];
    if (!lms_msg_get(p, key, v, sizeof(v))) return;
    strncpy(dst, v, cap - 1);
    dst[cap - 1] = '\0';
    (*changed)++;
    (void)err;
}

static void apply_int(const char* p, const char* key, int* dst, int lo, int hi,
                      int* changed, char* err, int errcap) {
    char v[64];
    if (!lms_msg_get(p, key, v, sizeof(v))) return;
    char* end = NULL;
    long x = strtol(v, &end, 10);
    if (end == v || x < lo || x > hi) {
        char msg[128];
        _snprintf(msg, sizeof(msg), "%s=%s 超出范围 [%d,%d]", key, v, lo, hi);
        msg[sizeof(msg) - 1] = '\0';
        set_err(err, errcap, msg);
        return;
    }
    *dst = (int)x;
    (*changed)++;
}

static void apply_bool(const char* p, const char* key, bool* dst,
                       int* changed, char* err, int errcap) {
    char v[32];
    if (!lms_msg_get(p, key, v, sizeof(v))) return;
    bool b;
    if (!parse_bool(v, &b)) {
        char msg[96];
        _snprintf(msg, sizeof(msg), "%s=%s 不是布尔值", key, v);
        msg[sizeof(msg) - 1] = '\0';
        set_err(err, errcap, msg);
        return;
    }
    *dst = b;
    (*changed)++;
}

void lms_agent_apply_cfg(const char* payload, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!payload) return;

    config_t next;
    copy_cfg(&next);
    bool oldNetlock = next.netlock_enabled;
    int changed = 0;

    {
        char srv[512];
        if (lms_msg_get(payload, "server.address", srv, sizeof(srv))) {
            if (!srv[0]) {
                set_err(err, errcap, "server.address 不能为空");
                return;
            }
            strncpy(next.server, srv, sizeof(next.server) - 1);
            next.server[sizeof(next.server) - 1] = '\0';
            changed++;
        }
    }
    apply_int(payload, "server.port", &next.port, 1, 65535, &changed, err, errcap);
    apply_int(payload, "sync.interval_minutes", &next.interval_minutes, 1, 1440, &changed, err, errcap);
    apply_int(payload, "sync.retry_seconds", &next.retry_seconds, 1, 3600, &changed, err, errcap);
    apply_int(payload, "sync.timeout_ms", &next.timeout_ms, 100, 10000, &changed, err, errcap);
    apply_int(payload, "sync.max_offset_ms", &next.max_offset_ms, 0, 86400000, &changed, err, errcap);
    apply_int(payload, "sync.min_offset_ms", &next.min_offset_ms, 0, 86400000, &changed, err, errcap);
    apply_bool(payload, "sync.force_enabled", &next.force_enabled, &changed, err, errcap);
    apply_bool(payload, "sync.force_flag", &next.force_flag, &changed, err, errcap);
    apply_bool(payload, "sync.sync_on_start", &next.sync_on_start, &changed, err, errcap);
    apply_bool(payload, "sync.allow_large_offset", &next.allow_large_offset, &changed, err, errcap);

    apply_bool(payload, "watermark.enabled", &next.watermark_enabled, &changed, err, errcap);
    apply_str(payload, "watermark.text", next.watermark_text, sizeof(next.watermark_text), &changed, err);
    apply_int(payload, "watermark.size", &next.watermark_size, 0, 400, &changed, err, errcap);
    apply_int(payload, "watermark.opacity", &next.watermark_opacity, 0, 255, &changed, err, errcap);
    apply_int(payload, "watermark.background", &next.watermark_background, 0, 255, &changed, err, errcap);
    {
        char v[32];
        if (lms_msg_get(payload, "watermark.layer", v, sizeof(v))) {
            if (_stricmp(v, "top") == 0) { next.watermark_on_top = true; changed++; }
            else if (_stricmp(v, "desktop") == 0) { next.watermark_on_top = false; changed++; }
            else set_err(err, errcap, "watermark.layer 只能是 desktop/top");
        }
    }

    apply_bool(payload, "netlock.enabled", &next.netlock_enabled, &changed, err, errcap);
    apply_bool(payload, "netlock.block_ui", &next.netlock_block_ui, &changed, err, errcap);
    apply_bool(payload, "netlock.hide_settings", &next.netlock_hide_settings, &changed, err, errcap);
    apply_bool(payload, "netlock.reenable_adapter", &next.netlock_reenable, &changed, err, errcap);
    apply_bool(payload, "netlock.restore_config", &next.netlock_restore_cfg, &changed, err, errcap);

    if (changed == 0) {
        if (!err || !err[0]) set_err(err, errcap, "没有可应用的字段");
        return;
    }

    if (!config_save(&next, a.cfgPath)) {
        set_err(err, errcap, "配置写入失败");
        return;
    }

    util_state_lock();
    *a.cfg = next;
    util_state_unlock();
    cguard_note_saved(a.cfgPath);

    watermark_apply(a.hInst, a.cfg);

    if (next.netlock_enabled && !oldNetlock) {
        netguard_start(a.cfg, a.cfgPath);
    } else if (!next.netlock_enabled && oldNetlock) {
        netguard_stop();
        if (util_is_elevated()) netguard_policy_remove();
    }
    lms_guard_reload(a.cfg);

    PostMessage(a.hwnd, WM_LMS_CFG_APPLIED, 0, 0);
    LOG_INFO("lms: applied %d config field(s) from teacher", changed);
}

void lms_agent_apply_guard(const char* payload, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!payload) return;

    config_t next;
    copy_cfg(&next);
    int changed = 0;

    apply_bool(payload, "guard.enabled", &next.guard.enabled, &changed, err, errcap);
    apply_int(payload, "guard.interval_ms", &next.guard.interval_ms, 500, 60000, &changed, err, errcap);

    int nkeep = lms_msg_get_int(payload, "nkeep", -1);
    if (nkeep >= 0) {
        next.guard.keep_n = 0;
        memset(next.guard.keep, 0, sizeof(next.guard.keep));
        for (int i = 0; i < nkeep && i < 16; i++) {
            char key[32], v[MAX_PATH];
            _snprintf(key, sizeof(key), "keep.%d", i);
            key[sizeof(key) - 1] = '\0';
            if (lms_msg_get(payload, key, v, sizeof(v)) && v[0]) {
                strncpy(next.guard.keep[i], v, sizeof(next.guard.keep[i]) - 1);
                next.guard.keep[i][sizeof(next.guard.keep[i]) - 1] = '\0';
                next.guard.keep_n = i + 1;
                changed++;
            }
        }
    }
    int nblock = lms_msg_get_int(payload, "nblock", -1);
    if (nblock >= 0) {
        next.guard.block_n = 0;
        memset(next.guard.block, 0, sizeof(next.guard.block));
        for (int i = 0; i < nblock && i < 32; i++) {
            char key[32], v[64];
            _snprintf(key, sizeof(key), "block.%d", i);
            key[sizeof(key) - 1] = '\0';
            if (lms_msg_get(payload, key, v, sizeof(v)) && v[0]) {
                strncpy(next.guard.block[i], v, sizeof(next.guard.block[i]) - 1);
                next.guard.block[i][sizeof(next.guard.block[i]) - 1] = '\0';
                next.guard.block_n = i + 1;
                changed++;
            }
        }
    }

    if (changed == 0) {
        if (!err || !err[0]) set_err(err, errcap, "守护策略为空");
        return;
    }
    if (!config_save(&next, a.cfgPath)) {
        set_err(err, errcap, "配置写入失败");
        return;
    }

    util_state_lock();
    *a.cfg = next;
    util_state_unlock();
    cguard_note_saved(a.cfgPath);
    lms_guard_reload(a.cfg);

    PostMessage(a.hwnd, WM_LMS_CFG_APPLIED, 0, 0);
    LOG_INFO("lms: guard policy applied (keep=%d block=%d)", next.guard.keep_n, next.guard.block_n);
}

/* ------------------------------------------------------------------ */
/* 收包分发                                                            */
/* ------------------------------------------------------------------ */

static void post_simple(int kind, const char* payload) {
    lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
    if (!m) return;
    m->kind = kind;
    if (payload) {
        strncpy(m->data, payload, sizeof(m->data) - 1);
        m->data[sizeof(m->data) - 1] = '\0';
    }
    if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
}

static void send_pong(void) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_PONG);
    lms_msg_add_int(&m, "offset", (long long)a.st->last_offset_ms);
    lms_msg_add_int(&m, "synced", (long long)a.st->last_sync_sec);
    send_msg(&m);
    lms_msg_free(&m);
}

static void dispatch(const char* payload) {
    const char* type = lms_msg_type(payload);

    if (strcmp(type, LMS_T_HELLO_OK) == 0) {
        a.retryMs = AGENT_RETRY_MIN;
        LOG_INFO("lms: connected to teacher, identity %s / %s", a.myHost, a.myIp);
        return;
    }
    if (strcmp(type, LMS_T_HELLO_ERR) == 0) {
        char reason[256] = "";
        lms_msg_get(payload, "reason", reason, sizeof(reason));
        LOG_WARN("lms: teacher rejected connection: %s", reason[0] ? reason : "?");
        disconnect("rejected");
        a.nextRetry = GetTickCount() + 15000;
        return;
    }
    if (strcmp(type, LMS_T_PING) == 0) {
        send_pong();
        return;
    }
    if (strcmp(type, LMS_T_MSG) == 0) {
        unsigned int id = (unsigned int)lms_msg_get_int(payload, "id", 0);
        if (id && seen_ack(id)) {
            lms_agent_ack(id);
            LOG_INFO("lms: duplicate message %u suppressed", id);
            return;
        }
        lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
        if (!m) return;
        m->kind = LMS_UI_MSG;
        m->id = id;
        m->need_ack = lms_msg_get_int(payload, "need_ack", 1);
        lms_msg_get(payload, "title", m->title, sizeof(m->title));
        lms_msg_get(payload, "body", m->body, sizeof(m->body));
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_MSG_CLEAR) == 0) {
        post_simple(LMS_UI_MSG_CLEAR, payload);
        return;
    }
    if (strcmp(type, LMS_T_CFG_SET) == 0) {
        post_simple(LMS_UI_CFG_SET, payload);
        return;
    }
    if (strcmp(type, LMS_T_GUARD_SET) == 0) {
        post_simple(LMS_UI_GUARD_SET, payload);
        return;
    }
    if (strcmp(type, LMS_T_CHECKIN_START) == 0) {
        lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
        if (!m) return;
        m->kind = LMS_UI_CHECKIN_START;
        lms_msg_get(payload, "sid", m->sid, sizeof(m->sid));
        lms_msg_get(payload, "name", m->name, sizeof(m->name));
        lms_msg_get(payload, "cls", m->cls, sizeof(m->cls));
        m->deadline_sec = lms_msg_get_int(payload, "deadline", 1200);

        strncpy(a.ckSid, m->sid, sizeof(a.ckSid) - 1);
        strncpy(a.ckName, m->name, sizeof(a.ckName) - 1);
        strncpy(a.ckCls, m->cls, sizeof(a.ckCls) - 1);
        a.inCheckin = true;

        LOG_INFO("lms: checkin start %s %s (%s)", m->cls, m->name, m->sid);
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_CHECKIN_RESULT) == 0) {
        lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
        if (!m) return;
        m->kind = LMS_UI_CHECKIN_RESULT;
        m->ok = lms_msg_get_int(payload, "ok", 0);
        lms_msg_get(payload, "msg", m->body, sizeof(m->body));
        if (m->ok) a.inCheckin = false;
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_CHECKIN_STOP) == 0) {
        a.inCheckin = false;
        post_simple(LMS_UI_CHECKIN_STOP, payload);
        return;
    }
    if (strcmp(type, LMS_T_KICK) == 0) {
        disconnect("kicked");
        a.nextRetry = GetTickCount() + 15000;
        return;
    }

    LOG_DEBUG("lms: unknown message type '%s'", type);
}

static void process_frames(void) {
    for (;;) {
        int r = lms_frame_pop(&a.in, s_payload, sizeof(s_payload));
        if (r == 0) break;
        if (r < 0) { disconnect("bad frame"); return; }
        dispatch(s_payload);
    }
}

/* ------------------------------------------------------------------ */
/* 连接线程                                                            */
/* ------------------------------------------------------------------ */

static bool try_connect(void) {
    config_t snap;
    copy_cfg(&snap);
    if (!snap.link.host[0]) {
        a.nextRetry = GetTickCount() + 10000;
        return false;
    }

    LONG seq = InterlockedCompareExchange(&a.reconnectSeq, 0, 0);
    SOCKET s = lms_connect(snap.link.host, snap.link.port, 3000);
    if (s == INVALID_SOCKET) {
        schedule_retry("connect failed");
        return false;
    }

    /* 连接期间用户可能又改了地址：这次连到的是旧目标，直接丢弃重来。 */
    if (InterlockedCompareExchange(&a.reconnectSeq, 0, 0) != seq) {
        closesocket(s);
        a.nextRetry = 0;
        LOG_INFO("lms: connection discarded (settings changed during connect)");
        return true;
    }

    refresh_identity();

    EnterCriticalSection(&a.cs);
    a.s = s;
    a.connected = true;
    a.lastRx = GetTickCount();
    lms_buf_clear(&a.in);
    lms_buf_clear(&a.out);
    LeaveCriticalSection(&a.cs);

    lms_msg_t m;
    lms_msg_init(&m, LMS_T_HELLO);
    lms_msg_add(&m, "token", snap.link.token);
    lms_msg_add(&m, "ip", a.myIp);
    lms_msg_add(&m, "ips", a.myIps);
    lms_msg_add(&m, "host", a.myHost);
    lms_msg_add(&m, "user", a.myUser);
    lms_msg_add(&m, "ver", LMS_VER);
    lms_msg_add_int(&m, "offset", (long long)a.st->last_offset_ms);
    lms_msg_add_int(&m, "synced", (long long)a.st->last_sync_sec);
    char key[16];
    for (int i = 0; i < a.recentN; i++) {
        _snprintf(key, sizeof(key), "ack.%d", i);
        key[sizeof(key) - 1] = '\0';
        lms_msg_add_int(&m, key, (long long)a.recent[i]);
    }
    send_msg(&m);
    lms_msg_free(&m);

    LOG_INFO("lms: connecting to teacher %s:%d", snap.link.host, snap.link.port);
    return true;
}

static DWORD WINAPI agent_thread(LPVOID param) {
    (void)param;
    LOG_INFO("lms: agent thread started");

    while (InterlockedCompareExchange(&a.stop, 0, 0) == 0) {
        if (!a.connected) {
            if (GetTickCount() >= a.nextRetry) try_connect();
            else Sleep(100);
            continue;
        }

        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(a.s, &rf);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        int sr = select(0, &rf, NULL, NULL, &tv);
        if (sr > 0) {
            int r = lms_recv_buf(a.s, &a.in);
            if (r < 0) {
                disconnect("connection closed");
            } else if (r > 0) {
                a.lastRx = GetTickCount();
                process_frames();
            }
        }

        EnterCriticalSection(&a.cs);
        if (a.connected && a.s != INVALID_SOCKET && a.out.len > 0) {
            if (lms_send_buf(a.s, &a.out) < 0) {
                LeaveCriticalSection(&a.cs);
                disconnect("send failed");
                continue;
            }
        }
        LeaveCriticalSection(&a.cs);

        if (GetTickCount() - a.lastRx > LMS_OFFLINE_MS)
            disconnect("heartbeat timeout");
    }

    LOG_INFO("lms: agent thread stopped");
    return 0;
}

void lms_agent_start(HWND hwnd, config_t* cfg, task_state_t* state,
                     const char* cfgPath, HINSTANCE hInst) {
    if (a.th) return;
    if (!a.csInit) {
        InitializeCriticalSection(&a.cs);
        a.csInit = true;
    }

    a.hwnd = hwnd;
    a.hInst = hInst;
    a.cfg = cfg;
    a.st = state;
    a.s = INVALID_SOCKET;
    a.connected = false;
    a.retryMs = AGENT_RETRY_MIN;
    a.nextRetry = 0;
    a.lastRx = 0;
    a.recentN = 0;
    a.inCheckin = false;
    a.ckSid[0] = a.ckName[0] = a.ckCls[0] = '\0';
    memset(a.recent, 0, sizeof(a.recent));
    a.cfgPath[0] = '\0';
    if (cfgPath) {
        strncpy(a.cfgPath, cfgPath, sizeof(a.cfgPath) - 1);
        a.cfgPath[sizeof(a.cfgPath) - 1] = '\0';
    }
    lms_buf_init(&a.in);
    lms_buf_init(&a.out);

    refresh_identity();

    InterlockedExchange(&a.stop, 0);
    a.th = CreateThread(NULL, 0, agent_thread, NULL, 0, NULL);
    if (!a.th) LOG_ERROR("lms: CreateThread failed err=%lu", GetLastError());
}

void lms_agent_stop(void) {
    if (!a.th) return;
    InterlockedExchange(&a.stop, 1);
    WaitForSingleObject(a.th, 5000);
    CloseHandle(a.th);
    a.th = NULL;

    EnterCriticalSection(&a.cs);
    if (a.s != INVALID_SOCKET) closesocket(a.s);
    a.s = INVALID_SOCKET;
    a.connected = false;
    lms_buf_free(&a.in);
    lms_buf_free(&a.out);
    LeaveCriticalSection(&a.cs);
}
