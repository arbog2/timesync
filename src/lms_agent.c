#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <wctype.h>   /* towlower：网卡描述里找虚拟网卡关键字 */

#include "lms_agent.h"
#include "lms_net.h"
#include "lms_guard.h"
#include "lms_rich.h"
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

    /* 最近处理过的消息键（session + id）。两者一起才唯一，见 lms_proto.h。
       老教师端不带 session，值为 0。 */
    struct { unsigned session; unsigned id; } recent[LMS_ACK_KEEP];
    int         recentN;

    char        myHost[64];
    char        myUser[64];
    char        myIp[46];
    char        myIps[256];
    char        myMac[LMS_MAC_STR_LEN];   /* 与 myIp 同一块网卡的 MAC，空=取不到 */

    volatile LONG reconnectSeq;
    volatile LONG dropConn;        /* UI 请求断开：连接线程看到后自己关 socket */

    bool        inCheckin;
    char        ckSid[32];
    char        ckName[32];
    char        ckCls[32];
    time_t      ckDeadline;        /* 签到绝对截止时刻，重启后按它算剩余时间 */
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

/* 虚拟网卡/隧道一律不参与选主网卡：Hyper-V、WSL、VMware 的 vEthernet 也会带
   一个 IPv4，排在物理网卡前面是常事。选错就会把虚拟网卡的 MAC 报给教师端，
   魔术包打过去永远叫不醒机器——同一批机器里"有的能唤醒、有的不能"多半是它。 */
static bool adapter_is_virtual(const IP_ADAPTER_ADDRESSES* aa) {
    static const WCHAR* kw[] = {
        L"vmware", L"virtualbox", L"hyper-v", L"virtual", L"tap-", L"tun",
        L"vpn", L"loopback", L"bluetooth", L"wi-fi direct", L"docker",
        L"wsl", L"npcap", L"wan miniport", L"zerotier", L"tailscale"
    };
    if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK) return true;
    if (aa->IfType == IF_TYPE_TUNNEL) return true;

    for (int i = 0; i < (int)(sizeof(kw) / sizeof(kw[0])); i++) {
        const WCHAR* p = aa->Description;
        size_t kl = wcslen(kw[i]);
        for (; p && *p; p++) {
            size_t j = 0;
            while (j < kl && p[j] &&
                   towlower(p[j]) == towlower(kw[i][j])) j++;
            if (j == kl) return true;
        }
    }
    return false;
}

/* 这块网卡上第一个可用的 IPv4；没有返回 false。 */
static bool adapter_first_ip(IP_ADAPTER_ADDRESSES* aa, char* out, int cap) {
    for (IP_ADAPTER_UNICAST_ADDRESS* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
        if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
        struct sockaddr_in* sin = (struct sockaddr_in*)ua->Address.lpSockaddr;
        unsigned char* b = (unsigned char*)&sin->sin_addr.S_un.S_addr;
        if (b[0] == 127 || b[0] == 0) continue;
        if (b[0] == 169 && b[1] == 254) continue;
        _snprintf(out, cap, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        out[cap - 1] = '\0';
        return true;
    }
    return false;
}

/* 取本机 IPv4 与网卡 MAC。
   first 是主 IP（上报给教师端、名单匹配都用它），mac 必须是**同一块物理网卡**的：
   教师端拿它发 WoL 魔术包，取到虚拟网卡就是白发。
   选择顺序：有线（有默认网关优先）> 无线/其它（有网关优先）；虚拟网卡全部排除。 */
static void collect_ips(char* first, int cap1, char* all, int cap2,
                        char* mac, int mac_cap) {
    first[0] = '\0';
    all[0] = '\0';
    if (mac_cap > 0) mac[0] = '\0';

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

    /* 先定主网卡：rank 越小越优先；同 rank 取第一个有 IPv4 的 */
    IP_ADAPTER_ADDRESSES* best = NULL;
    int bestRank = 99;
    for (IP_ADAPTER_ADDRESSES* aa = buf; aa; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        if (adapter_is_virtual(aa)) continue;

        char ip[46];
        if (!adapter_first_ip(aa, ip, sizeof(ip))) continue;

        bool gw = (aa->FirstGatewayAddress != NULL);
        bool eth = (aa->IfType == IF_TYPE_ETHERNET_CSMACD);
        /* 有线永远排在无线前面：WoL 只对有线有效，哪怕无线才是默认路由出口。
           同是有线时才看有没有默认网关。 */
        int rank = eth ? (gw ? 0 : 1) : (gw ? 2 : 3);
        if (rank < bestRank) { bestRank = rank; best = aa; }
    }

    if (best) {
        adapter_first_ip(best, first, cap1);
        if (mac_cap > 0 && best->PhysicalAddressLength == 6) {
            _snprintf(mac, mac_cap, "%02X-%02X-%02X-%02X-%02X-%02X",
                      best->PhysicalAddress[0], best->PhysicalAddress[1],
                      best->PhysicalAddress[2], best->PhysicalAddress[3],
                      best->PhysicalAddress[4], best->PhysicalAddress[5]);
            mac[mac_cap - 1] = '\0';
        }
        LOG_INFO("lms: primary adapter rank %d, ip %s mac %s",
                 bestRank, first[0] ? first : "-", mac[0] ? mac : "-");
    }

    /* 所有 IP 仍然全量上报：名单/定位会用到，和主网卡选择无关 */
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
    collect_ips(a.myIp, sizeof(a.myIp), a.myIps, sizeof(a.myIps),
                a.myMac, sizeof(a.myMac));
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

static void remember_ack(unsigned int id, unsigned int session) {
    if (!id) return;
    for (int i = 0; i < a.recentN; i++)
        if (a.recent[i].id == id && a.recent[i].session == session) return;
    int slot;
    if (a.recentN < LMS_ACK_KEEP) slot = a.recentN++;
    else {
        for (int i = 1; i < LMS_ACK_KEEP; i++) a.recent[i - 1] = a.recent[i];
        slot = LMS_ACK_KEEP - 1;
    }
    a.recent[slot].id = id;
    a.recent[slot].session = session;
}

static bool seen_ack(unsigned int id, unsigned int session) {
    for (int i = 0; i < a.recentN; i++)
        if (a.recent[i].id == id && a.recent[i].session == session) return true;
    return false;
}

void lms_agent_ack_state(unsigned int id, unsigned int session, const char* state) {
    if (!id) return;
    remember_ack(id, session);
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG_ACK);
    lms_msg_add_int(&m, "id", (long long)id);
    if (session) lms_msg_add_int(&m, "s", (long long)session);
    lms_msg_add(&m, "state", state && state[0] ? state : "confirmed");
    send_msg(&m);
    lms_msg_free(&m);
}

void lms_agent_ack(unsigned int id, unsigned int session) {
    lms_agent_ack_state(id, session, "confirmed");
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

/* 本进程的启动时刻（unix 秒）。
   不能用 time(NULL) - GetTickCount64()：那是"系统开机时刻"，同一台机器上
   进程重启多少次都不变，教师端永远判不出"重启完成"。
   取 GetProcessTimes 的创建时间，顺便不受改系统时钟影响（本程序正好会改）。 */
static long long self_boot_time(void) {
    FILETIME ct, et, kt, ut;
    if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) return 0;

    ULARGE_INTEGER u;
    u.LowPart = ct.dwLowDateTime;
    u.HighPart = ct.dwHighDateTime;
    /* FILETIME 是 1601-01-01 起的 100ns 计数 */
    return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

/* 系统本次开机时刻（unix 秒）。判"整机重启"用：
   进程重启只改 self_boot_time，整机重启两个都会变，教师端要求两者都变。 */
static long long self_sys_boot_time(void) {
    return (long long)time(NULL) - (long long)(GetTickCount64() / 1000);
}

bool lms_agent_in_checkin(void) { return a.inCheckin; }
bool lms_agent_connected(void) { return a.connected; }

/* ------------------------------------------------------------------ */
/* 签到状态落盘                                                        */
/* ------------------------------------------------------------------ */

/* 签到中重启（更新生效、进程崩溃、老师强制重启被拒但仍有别的路径）
   不能让锁屏卡片凭空消失——学生重启一次就逃掉签到，这个功能就形同虚设。
   只存"还没签完"的那一次：签到成功或老师结束时删掉文件。
   存绝对截止时刻，重启后按它算剩余秒数，不能重新计时。 */
static void checkin_state_path(char* out, int cap) {
    char prog[MAX_PATH] = "";
    if (GetEnvironmentVariableA("ProgramData", prog, sizeof(prog)) && prog[0])
        _snprintf(out, cap, "%s\\LANTimeSync\\checkin.state", prog);
    else
        _snprintf(out, cap, "checkin.state");
    out[cap - 1] = '\0';
}

static void checkin_save(void) {
    char path[MAX_PATH];
    checkin_state_path(path, sizeof(path));

    FILE* f = fopen(path, "w");
    if (!f) {
        LOG_WARN("lms: cannot write checkin state %s", path);
        return;
    }
    fprintf(f, "sid=%.31s\n", a.ckSid);
    fprintf(f, "name=%.31s\n", a.ckName);
    fprintf(f, "cls=%.31s\n", a.ckCls);
    fprintf(f, "deadline=%lld\n", (long long)a.ckDeadline);
    fclose(f);
}

static void checkin_clear(void) {
    char path[MAX_PATH];
    checkin_state_path(path, sizeof(path));
    DeleteFileA(path);
}

bool lms_agent_checkin_state(char* cls, int ccap, char* name, int ncap,
                             char* sid, int scap, int* remain_sec) {
    char path[MAX_PATH];
    checkin_state_path(path, sizeof(path));

    FILE* f = fopen(path, "r");
    if (!f) return false;

    char lsid[32] = "", lname[32] = "", lcls[32] = "";
    long long deadline = 0;
    char line[256];

    while (fgets(line, sizeof(line), f)) {
        char* nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "sid=", 4) == 0)
            strncpy(lsid, line + 4, sizeof(lsid) - 1);
        else if (strncmp(line, "name=", 5) == 0)
            strncpy(lname, line + 5, sizeof(lname) - 1);
        else if (strncmp(line, "cls=", 4) == 0)
            strncpy(lcls, line + 4, sizeof(lcls) - 1);
        else if (strncmp(line, "deadline=", 9) == 0)
            deadline = _strtoi64(line + 9, NULL, 10);
    }
    fclose(f);

    /* 过期就删：留着它只会在下次启动时弹一张早就无效的锁屏卡片 */
    long long now = (long long)time(NULL);
    if (!lsid[0] || deadline <= now + 5) {
        DeleteFileA(path);
        return false;
    }

    if (cls && ccap > 0)  { strncpy(cls, lcls, ccap - 1);   cls[ccap - 1] = '\0'; }
    if (name && ncap > 0) { strncpy(name, lname, ncap - 1); name[ncap - 1] = '\0'; }
    if (sid && scap > 0)  { strncpy(sid, lsid, scap - 1);   sid[scap - 1] = '\0'; }
    if (remain_sec) *remain_sec = (int)(deadline - now);
    return true;
}

/* UI 线程调关机 API 失败时补一个失败回执：教师端立刻能标"重启失败"，
   不用干等 5 分钟超时。关机同理，走同一个出口，只是报文类型不同。 */
static void power_failed(const char* reason, bool shutdown) {
    const char* def = shutdown ? "关机失败" : "重启失败";

    lms_msg_t m;
    lms_msg_init(&m, shutdown ? LMS_T_SHUTDOWN_OS_ACK : LMS_T_REBOOT_OS_ACK);
    lms_msg_add_int(&m, "ok", 0);
    lms_msg_add(&m, "reason", reason && reason[0] ? reason : def);
    send_msg(&m);
    lms_msg_free(&m);
    LOG_WARN("lms: os %s failed: %s", shutdown ? "shutdown" : "reboot",
             reason && reason[0] ? reason : "-");
}

void lms_agent_reboot_failed(const char* reason) { power_failed(reason, false); }
void lms_agent_shutdown_failed(const char* reason) { power_failed(reason, true); }

/* 只置标志，不在这里关 socket。
   连接线程此刻可能正阻塞在 select/recv 里用着这个句柄；从 UI 线程把它关掉，
   轻则读到已失效的句柄，重则句柄编号被系统复用给别的 socket 后串数据。
   连接线程每轮都会看一眼标志，由它自己断开并马上重连。 */
void lms_agent_reconnect(void) {
    if (!a.csInit) return;
    InterlockedIncrement(&a.reconnectSeq);
    InterlockedExchange(&a.dropConn, 1);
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
    /* 任何一个字段越界/格式错，整批都不落盘。
       以前是"能用的先存、再回失败"，结果教师端显示失败、学生端却已经改了，
       两边对不上，排查时谁也说不清学生机现在到底是什么配置。 */
    if (err && err[0]) return;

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
    if (err && err[0]) return;      /* 同上：有非法字段就整批拒绝 */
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

/* ------------------------------------------------------------------ */
/* 批量更新：接收、落盘、校验                                          */
/* ------------------------------------------------------------------ */

/* 下载完成后只到 READY：老师点「生效」才会收到 UPD_APPLY。
   学生机正在做题，自动重启会把人打断。 */
static struct {
    FILE*     f;
    WCHAR     part[MAX_PATH * 2];   /* .part 的完整路径 */
    unsigned  id;
    int       total;
    int       chunk;
    int       next;                 /* 期望的下一块序号 */
    long long size;
    long long written;
    char      sha256[65];
    char      build[32];
    char      arch[8];
    bool      ready;                /* 校验通过，等生效 */
    bool      applying;
} s_upd;

static void u2w_(const char* s, WCHAR* out, int cch) {
    out[0] = L'\0';
    if (!s || cch <= 0) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cch);
    out[cch - 1] = L'\0';
}

static bool upd_dir(WCHAR* out, int cch) {
    WCHAR prog[MAX_PATH] = L"";
    if (!GetEnvironmentVariableW(L"ProgramData", prog, MAX_PATH)) return false;
    _snwprintf(out, cch, L"%s\\LANTimeSync\\update", prog);
    out[cch - 1] = L'\0';
    return true;
}

static void upd_result(unsigned id, const char* state,
                       const char* reason, const char* build) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_UPD_RESULT);
    lms_msg_add_int(&m, "id", (long long)id);
    lms_msg_add(&m, "state", state);
    if (reason && reason[0]) lms_msg_add(&m, "reason", reason);
    if (build && build[0])   lms_msg_add(&m, "build", build);
    send_msg(&m);
    lms_msg_free(&m);
}

static void upd_ack(int seq, int pct) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_UPD_ACK);
    lms_msg_add_int(&m, "id", (long long)s_upd.id);
    lms_msg_add_int(&m, "seq", seq);
    lms_msg_add_int(&m, "pct", pct);
    send_msg(&m);
    lms_msg_free(&m);
}

static void upd_drop(void) {
    if (s_upd.f) { fclose(s_upd.f); s_upd.f = NULL; }
    if (s_upd.part[0]) DeleteFileW(s_upd.part);
    memset(&s_upd, 0, sizeof(s_upd));
}

static void upd_on_begin(const char* payload) {
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    char build[32] = "", arch[8] = "", sha[65] = "";
    lms_msg_get(payload, "build", build, sizeof(build));
    lms_msg_get(payload, "arch", arch, sizeof(arch));
    lms_msg_get(payload, "sha256", sha, sizeof(sha));
    int total = lms_msg_get_int(payload, "total", 0);
    int chunk = lms_msg_get_int(payload, "chunk", LMS_MAX_CHUNK);
    long long size = lms_msg_get_int(payload, "size", 0);

    upd_drop();

    if (id == 0 || total <= 0 || chunk <= 0 || chunk > LMS_MAX_CHUNK ||
        size <= 0 || !sha[0] || !build[0]) {
        upd_result(id, "rejected", "包信息不完整", "");
        return;
    }

    /* 二次校验：教师端的判断可能是过期的，这里以自身为准。 */
    if (strcmp(arch, util_arch()) != 0) {
        upd_result(id, "rejected", "架构不符", "");
        return;
    }
    char self[32] = "";
    util_self_build(self, sizeof(self));
    int cmp = util_vercmp(self, build);
    if (cmp > 0) {
        /* 学生端比包还新：拒绝降级。同版本放行——教师端可能在做统一刷机。 */
        upd_result(id, "rejected", "版本更高，不降级", self);
        return;
    }

    WCHAR dir[MAX_PATH] = L"", path[MAX_PATH * 2] = L"";
    if (!upd_dir(dir, MAX_PATH)) {
        upd_result(id, "rejected", "读不到 ProgramData", "");
        return;
    }
    CreateDirectoryW(dir, NULL);

    WCHAR wbuild[32];
    u2w_(build, wbuild, 32);
    _snwprintf(path, MAX_PATH * 2, L"%s\\timesync-%ls.part", dir, wbuild);
    path[MAX_PATH * 2 - 1] = L'\0';

    if (_wfopen_s(&s_upd.f, path, L"wb") != 0 || !s_upd.f) {
        s_upd.f = NULL;
        upd_result(id, "failed", "无法写入更新目录", "");
        return;
    }
    wcscpy(s_upd.part, path);

    s_upd.id = id;
    s_upd.total = total;
    s_upd.chunk = chunk;
    s_upd.next = 0;
    s_upd.size = size;
    s_upd.written = 0;
    util_utf8_copy(s_upd.sha256, sizeof(s_upd.sha256), sha);
    util_utf8_copy(s_upd.build, sizeof(s_upd.build), build);
    util_utf8_copy(s_upd.arch, sizeof(s_upd.arch), arch);
    s_upd.ready = false;

    LOG_INFO("lms: update recv start %s (%lld bytes, %d chunks)",
             build, size, total);

    upd_ack(-1, 0);   /* 就绪，请求第 0 块 */
}

static void upd_on_chunk(const char* payload) {
    if (!s_upd.f) return;

    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    int seq = lms_msg_get_int(payload, "seq", -1);
    if (id != s_upd.id) return;
    /* 等于已收的下一块才写，重复块直接重发 ACK（教师端超时重发会撞上这里） */
    if (seq < s_upd.next) { upd_ack(seq, (int)(s_upd.written * 100 / s_upd.size)); return; }
    if (seq != s_upd.next) return;

    static char b64[LMS_MAX_CHUNK * 2 + 8];
    static unsigned char raw[LMS_MAX_CHUNK];
    if (!lms_msg_get(payload, "data", b64, sizeof(b64))) {
        upd_result(s_upd.id, "failed", "数据块超长", "");
        upd_drop();
        return;
    }
    int n = lms_b64_decode(b64, raw, sizeof(raw));
    if (n <= 0) {
        upd_result(s_upd.id, "failed", "数据块损坏", "");
        upd_drop();
        return;
    }
    if (fwrite(raw, 1, (size_t)n, s_upd.f) != (size_t)n) {
        upd_result(s_upd.id, "failed", "写盘失败", "");
        upd_drop();
        return;
    }

    s_upd.written += n;
    s_upd.next++;

    int pct = s_upd.size > 0 ? (int)(s_upd.written * 100 / s_upd.size) : 0;
    upd_ack(seq, pct);
}

static void upd_on_end(void) {
    if (!s_upd.f) return;

    fclose(s_upd.f);
    s_upd.f = NULL;

    if (s_upd.written != s_upd.size) {
        upd_result(s_upd.id, "failed", "大小不符", "");
        upd_drop();
        return;
    }

    char path[MAX_PATH * 2] = "";
    WideCharToMultiByte(CP_UTF8, 0, s_upd.part, -1, path, sizeof(path), NULL, NULL);

    char sha[65] = "";
    if (!util_sha256_file(path, sha, sizeof(sha)) || _stricmp(sha, s_upd.sha256) != 0) {
        upd_result(s_upd.id, "failed", "校验值不符", "");
        upd_drop();
        return;
    }

    s_upd.ready = true;
    LOG_INFO("lms: update downloaded %s, waiting for apply", s_upd.build);
    upd_result(s_upd.id, "ready", "", s_upd.build);
}

/* 老师点「生效」：把 .part 交给 updater 副本，本进程退出，由它替换 exe。
   不能自己覆盖自己——映像正在被映射。 */
static void upd_on_apply(const char* payload) {
    (void)payload;

    if (!s_upd.ready || !s_upd.part[0]) {
        upd_result(s_upd.id, "failed", "尚未下载完成", "");
        return;
    }
    if (s_upd.applying) return;
    s_upd.applying = true;

    WCHAR self[MAX_PATH] = L"";
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) {
        upd_result(s_upd.id, "failed", "取不到自身路径", "");
        return;
    }

    /* 副本必须换个文件名，否则和正在运行的映像同名，替换时会被占用 */
    WCHAR tmpDir[MAX_PATH] = L"", upd[MAX_PATH * 2] = L"";
    GetTempPathW(MAX_PATH, tmpDir);
    _snwprintf(upd, MAX_PATH * 2, L"%stsupd_%lu.exe", tmpDir,
               (unsigned long)GetCurrentProcessId());
    upd[MAX_PATH * 2 - 1] = L'\0';

    if (!CopyFileW(self, upd, FALSE)) {
        upd_result(s_upd.id, "failed", "无法创建更新程序", "");
        s_upd.applying = false;
        return;
    }

    WCHAR cmd[MAX_PATH * 6] = L"";
    _snwprintf(cmd, MAX_PATH * 6, L"\"%s\" --apply-update \"%s\" \"%s\" %lu",
               upd, s_upd.part, self, (unsigned long)GetCurrentProcessId());
    cmd[MAX_PATH * 6 - 1] = L'\0';

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(upd, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        upd_result(s_upd.id, "failed", "无法启动更新程序", "");
        DeleteFileW(upd);
        s_upd.applying = false;
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    upd_result(s_upd.id, "applying", "", "");
    LOG_INFO("lms: update apply started, exiting for replace");

    /* 交给 UI 线程走正常退出流程（写退出标记、停 worker、销毁窗口）。
       网络线程不能直接 DestroyWindow。 */
    if (a.hwnd) PostMessage(a.hwnd, WM_LMS_UPDATE_APPLY, 0, 0);
}

/* ------------------------------------------------------------------ */
/* 富文本消息：分块接收                                               */
/* ------------------------------------------------------------------ */

/* 组装上下文。网络线程是单线程的，这里不需要额外加锁。
   一次只组装一条：新来一条 BEGIN 就把旧的丢掉（教师端会重发）。 */
typedef struct {
    bool           used;
    unsigned       id, session;
    int            need_ack, sticky;
    char           title[LMS_MAX_TITLE];
    int            rtf_len, rtf_got;
    int            img_n;
    int            img_len[LMS_MAX_MSG_IMG];
    int            img_w[LMS_MAX_MSG_IMG];
    int            img_h[LMS_MAX_MSG_IMG];
    int            img_got[LMS_MAX_MSG_IMG];
    int            total, got;
    char*          rtf;
    unsigned char* img[LMS_MAX_MSG_IMG];
    DWORD          at;
} rich_asm_t;

static rich_asm_t s_rich;

static void rich_drop(void) {
    if (s_rich.rtf) { free(s_rich.rtf); s_rich.rtf = NULL; }
    for (int i = 0; i < LMS_MAX_MSG_IMG; i++) {
        if (s_rich.img[i]) { free(s_rich.img[i]); s_rich.img[i] = NULL; }
        s_rich.img_got[i] = 0;
    }
    memset(&s_rich, 0, sizeof(s_rich));
}

/* 请求第 seq 块。ACK 的 seq 语义是"接下来要哪一块"。 */
static void rich_request(unsigned id, unsigned sess, int seq) {
    lms_msg_t m;
    lms_msg_init(&m, LMS_T_MSG_RICH_ACK);
    lms_msg_add_int(&m, "id", id);
    lms_msg_add_int(&m, "s", sess);
    lms_msg_add_int(&m, "seq", seq);
    send_payload((const char*)m.b.p, m.b.len);
    lms_msg_free(&m);
}

/* "1024,2048" → 长度表 */
static int rich_parse_lens(const char* csv, int* out, int maxn) {
    int n = 0;
    const char* p = csv;
    while (*p && n < maxn) {
        while (*p == ',' || *p == ' ') p++;
        if (*p < '0' || *p > '9') break;
        int v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
        out[n++] = v;
    }
    return n;
}

static void rich_on_begin(const char* payload) {
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    unsigned sess = (unsigned)lms_msg_get_int(payload, "s", 0);
    int total = lms_msg_get_int(payload, "total", 0);
    int rtf_len = lms_msg_get_int(payload, "rtf_len", 0);
    int img_n = lms_msg_get_int(payload, "img_n", 0);
    if (!id || total <= 0 || total > 4096) return;
    if (rtf_len < 0 || rtf_len > LMS_MAX_RTF) return;
    if (img_n < 0 || img_n > LMS_MAX_MSG_IMG) return;

    rich_drop();
    memset(&s_rich, 0, sizeof(s_rich));
    s_rich.used = true;
    s_rich.id = id;
    s_rich.session = sess;
    s_rich.need_ack = lms_msg_get_int(payload, "need_ack", 1);
    s_rich.sticky = lms_msg_get_int(payload, "sticky", 0);
    s_rich.rtf_len = rtf_len;
    s_rich.img_n = img_n;
    s_rich.total = total;
    s_rich.at = GetTickCount();
    lms_msg_get(payload, "title", s_rich.title, sizeof(s_rich.title));

    char lens[192] = "";
    lms_msg_get(payload, "img_len", lens, sizeof(lens));
    rich_parse_lens(lens, s_rich.img_len, LMS_MAX_MSG_IMG);

    /* 宽高：老教师端不发这两个字段，解析不到就是全 0，
       绘制时回退到"解码后再取尺寸"，不能当成错误。 */
    char ws[192] = "", hs[192] = "";
    lms_msg_get(payload, "img_w", ws, sizeof(ws));
    lms_msg_get(payload, "img_h", hs, sizeof(hs));
    if (ws[0]) rich_parse_lens(ws, s_rich.img_w, LMS_MAX_MSG_IMG);
    if (hs[0]) rich_parse_lens(hs, s_rich.img_h, LMS_MAX_MSG_IMG);

    if (rtf_len > 0) {
        s_rich.rtf = (char*)malloc((size_t)rtf_len + 1);
        if (!s_rich.rtf) { rich_drop(); return; }
    }
    for (int i = 0; i < img_n; i++) {
        if (s_rich.img_len[i] <= 0 || s_rich.img_len[i] > LMS_MAX_IMG_BYTES) continue;
        s_rich.img[i] = (unsigned char*)malloc((size_t)s_rich.img_len[i]);
        if (!s_rich.img[i]) { rich_drop(); return; }
    }

    LOG_INFO("lms: rich begin %u/%u rtf=%d img=%d total=%d",
             sess, id, rtf_len, img_n, total);
    rich_request(id, sess, 0);
}

static void rich_on_chunk(const char* payload) {
    if (!s_rich.used) return;
    unsigned id = (unsigned)lms_msg_get_int(payload, "id", 0);
    unsigned sess = (unsigned)lms_msg_get_int(payload, "s", 0);
    int seq = lms_msg_get_int(payload, "seq", -1);
    int seg = lms_msg_get_int(payload, "seg", 0);
    int idx = lms_msg_get_int(payload, "idx", 0);
    if (id != s_rich.id) return;
    if (sess && s_rich.session && sess != s_rich.session) return;
    if (seq < 0 || seq >= s_rich.total) return;
    if (idx < 0 || idx >= LMS_MAX_MSG_IMG) return;

    /* 16KB 原始数据 → 21.8KB base64，32KB 缓冲够用 */
    static char b64[40 * 1024];
    if (!lms_msg_get(payload, "data", b64, sizeof(b64)) || !b64[0]) return;

    size_t bl = strlen(b64);
    unsigned char* raw = (unsigned char*)malloc(bl);
    if (!raw) return;
    int n = lms_b64_decode(b64, raw, (int)bl);
    if (n <= 0) { free(raw); return; }

    if (seg == 0) {
        if (s_rich.rtf && s_rich.rtf_got + n <= s_rich.rtf_len) {
            memcpy(s_rich.rtf + s_rich.rtf_got, raw, (size_t)n);
            s_rich.rtf_got += n;
        }
    } else {
        if (s_rich.img[idx] && s_rich.img_got[idx] + n <= s_rich.img_len[idx]) {
            memcpy(s_rich.img[idx] + s_rich.img_got[idx], raw, (size_t)n);
            s_rich.img_got[idx] += n;
        }
    }
    free(raw);
    s_rich.got++;
    rich_request(id, sess, seq + 1);
}

static void rich_on_end(void) {
    if (!s_rich.used) return;
    /* 长度对不上说明中间少了一块，直接丢，别把半截内容弹到学生屏上 */
    if (s_rich.rtf_got != s_rich.rtf_len) {
        LOG_WARN("lms: rich %u/%u rtf incomplete %d/%d",
                 s_rich.session, s_rich.id, s_rich.rtf_got, s_rich.rtf_len);
        rich_drop();
        return;
    }
    for (int i = 0; i < s_rich.img_n; i++) {
        if (s_rich.img_got[i] != s_rich.img_len[i]) {
            LOG_WARN("lms: rich %u/%u img %d incomplete", s_rich.session, s_rich.id, i);
            rich_drop();
            return;
        }
    }

    lms_rich_payload_t* pay = lms_rich_alloc();
    if (!pay) { rich_drop(); return; }
    pay->rtf = s_rich.rtf;
    s_rich.rtf = NULL;                 /* 所有权转给 payload */
    pay->rtf_len = s_rich.rtf_len;
    pay->img_n = s_rich.img_n;
    for (int i = 0; i < s_rich.img_n; i++) {
        pay->img[i].png = s_rich.img[i];
        s_rich.img[i] = NULL;
        pay->img[i].len = s_rich.img_len[i];
        pay->img[i].w = s_rich.img_w[i];
        pay->img[i].h = s_rich.img_h[i];
    }

    lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
    if (!m) { lms_rich_free(pay); rich_drop(); return; }
    m->kind = s_rich.sticky ? LMS_UI_MSG_PIN : LMS_UI_MSG;
    m->id = s_rich.id;
    m->session = s_rich.session;
    m->need_ack = s_rich.need_ack;
    strncpy(m->title, s_rich.title, sizeof(m->title) - 1);
    m->rich = pay;

    LOG_INFO("lms: rich message %u/%u assembled (%d bytes rtf, %d img)",
             s_rich.session, s_rich.id, pay->rtf_len, pay->img_n);
    rich_drop();
    if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) {
        free(m);
        lms_rich_free(pay);
    }
}

/* 教师端要求整机重启 / 关机：先回执，再交给 UI 线程按错峰秒数执行。
   两个动作只差报文类型和目标 WM_ 消息，其余（错峰、签到拒绝）完全一致，
   合成一处，免得日后只改了一边。 */
static void handle_power_req(const char* payload, bool shutdown) {
    int delay = lms_msg_get_int(payload, "delay", 0);
    if (delay < 0) delay = 0;
    if (delay > 10) delay = 10;

    bool refuse = a.inCheckin;
    lms_msg_t r;
    lms_msg_init(&r, shutdown ? LMS_T_SHUTDOWN_OS_ACK : LMS_T_REBOOT_OS_ACK);
    lms_msg_add_int(&r, "ok", refuse ? 0 : 1);
    if (refuse) lms_msg_add(&r, "reason", shutdown ? "签到中，拒绝关机" : "签到中，拒绝重启");
    send_msg(&r);
    lms_msg_free(&r);

    if (refuse) {
        LOG_WARN("lms: os %s refused (checkin in progress)", shutdown ? "shutdown" : "reboot");
        return;
    }
    LOG_INFO("lms: os %s requested by teacher (delay %ds)", shutdown ? "shutdown" : "reboot", delay);
    /* 网络线程不能调关机 API：交给 UI 线程，失败时它再回一个 ok=0 */
    if (a.hwnd)
        PostMessage(a.hwnd, shutdown ? WM_LMS_SHUTDOWN : WM_LMS_REBOOT, (WPARAM)delay, 0);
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
    if (strcmp(type, LMS_T_MSG_RICH_BEGIN) == 0) { rich_on_begin(payload); return; }
    if (strcmp(type, LMS_T_MSG_RICH_CHUNK) == 0) { rich_on_chunk(payload); return; }
    if (strcmp(type, LMS_T_MSG_RICH_END) == 0)   { rich_on_end(); return; }
    if (strcmp(type, LMS_T_MSG_RICH_ABORT) == 0) { rich_drop(); return; }
    if (strcmp(type, LMS_T_MSG) == 0) {
        unsigned int id = (unsigned int)lms_msg_get_int(payload, "id", 0);
        unsigned int sess = (unsigned int)lms_msg_get_int(payload, "s", 0);
        if (id && seen_ack(id, sess)) {
            lms_agent_ack(id, sess);
            LOG_INFO("lms: duplicate message %u/%u suppressed", sess, id);
            return;
        }
        lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
        if (!m) return;
        m->kind = LMS_UI_MSG;
        m->id = id;
        m->session = sess;
        m->need_ack = lms_msg_get_int(payload, "need_ack", 1);
        lms_msg_get(payload, "title", m->title, sizeof(m->title));
        lms_msg_get(payload, "body", m->body, sizeof(m->body));
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_MSG_PIN) == 0) {
        /* 常驻消息：不确认、不阻断，只摆一张置顶卡片，撤回时走 MSG_CLEAR。
           不做去重——教师端在重连后会把当前常驻消息补发一次，重建卡片是正常的。 */
        lms_ui_msg_t* m = (lms_ui_msg_t*)calloc(1, sizeof(*m));
        if (!m) return;
        m->kind = LMS_UI_MSG_PIN;
        m->id = (unsigned int)lms_msg_get_int(payload, "id", 0);
        m->session = (unsigned int)lms_msg_get_int(payload, "s", 0);
        lms_msg_get(payload, "title", m->title, sizeof(m->title));
        lms_msg_get(payload, "body", m->body, sizeof(m->body));
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_MSG_CLEAR) == 0) {
        /* 撤回一条还在组装的富文本消息：直接丢掉，别等它收完 */
        unsigned cid = (unsigned)lms_msg_get_int(payload, "id", 0);
        unsigned cs = (unsigned)lms_msg_get_int(payload, "s", 0);
        if (s_rich.used && cid && cid == s_rich.id &&
            (!cs || !s_rich.session || cs == s_rich.session)) {
            rich_drop();
        }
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
        a.ckDeadline = time(NULL) + (m->deadline_sec > 0 ? m->deadline_sec : 1200);
        checkin_save();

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
        if (m->ok) { a.inCheckin = false; checkin_clear(); }
        if (!PostMessage(a.hwnd, WM_LMS_NOTIFY, 0, (LPARAM)m)) free(m);
        return;
    }
    if (strcmp(type, LMS_T_CHECKIN_STOP) == 0) {
        a.inCheckin = false;
        checkin_clear();
        post_simple(LMS_UI_CHECKIN_STOP, payload);
        return;
    }
    if (strcmp(type, LMS_T_UPD_BEGIN) == 0)  { upd_on_begin(payload); return; }
    if (strcmp(type, LMS_T_UPD_CHUNK) == 0)  { upd_on_chunk(payload); return; }
    if (strcmp(type, LMS_T_UPD_END) == 0)    { upd_on_end(); return; }
    if (strcmp(type, LMS_T_UPD_APPLY) == 0)  { upd_on_apply(payload); return; }
    if (strcmp(type, LMS_T_UPD_ABORT) == 0) {
        if (s_upd.id) upd_result(s_upd.id, "failed", "教师端取消", "");
        upd_drop();
        return;
    }
    if (strcmp(type, LMS_T_KICK) == 0) {
        disconnect("kicked");
        a.nextRetry = GetTickCount() + 15000;
        return;
    }
    if (strcmp(type, LMS_T_REBOOT_OS) == 0)   { handle_power_req(payload, false); return; }
    if (strcmp(type, LMS_T_SHUTDOWN_OS) == 0) { handle_power_req(payload, true);  return; }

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
    if (!snap.link.token[0] && a.retryMs == AGENT_RETRY_MIN)
        LOG_WARN("lms: no shared token set; a rogue teacher would be trusted");
    lms_msg_add(&m, "ip", a.myIp);
    lms_msg_add(&m, "ips", a.myIps);
    lms_msg_add(&m, "host", a.myHost);
    lms_msg_add(&m, "user", a.myUser);
    lms_msg_add(&m, "ver", LMS_VER);
    /* 文件版本与进程架构：更新包按这两项匹配。
       ver 是协议版本，build 是 exe 的 FileVersion，两者不能混用——
       协议没变但程序改了版本时，只有 build 会变。 */
    char selfBuild[32] = "";
    util_self_build(selfBuild, sizeof(selfBuild));
    lms_msg_add(&m, "build", selfBuild[0] ? selfBuild : "0.0.0.0");
    lms_msg_add(&m, "arch", util_arch());
    /* 网卡 MAC：教师端发 WoL 魔术包用，也拿来在 DHCP 换 IP 后认回同一台机器。
       没有这个字段的老教师端会直接忽略。 */
    if (a.myMac[0]) lms_msg_add(&m, "mac", a.myMac);
    /* 能力声明：教师端据此判断能否保证撤回生效（老学生端不发这个字段） */
    lms_msg_add(&m, "cap", LMS_CAP_RECALL "," LMS_CAP_UPDATE "," LMS_CAP_REBOOT_OS
                "," LMS_CAP_SHUTDOWN_OS "," LMS_CAP_RICHMSG);
    /* 进程启动时刻 + 本次开机时刻（unix 秒）：教师端判"整机重启完成"用。
       只看"断线又上线"会把网络抖动当成重启成功；只看进程启动时刻，
       客户端崩溃被看门狗拉回来也会被当成重启。两个都变才算真重启。 */
    lms_msg_add_int(&m, "boot", self_boot_time());
    lms_msg_add_int(&m, "sysboot", self_sys_boot_time());
    lms_msg_add_int(&m, "offset", (long long)a.st->last_offset_ms);
    lms_msg_add_int(&m, "synced", (long long)a.st->last_sync_sec);
    /* 已处理过的消息键，教师端重连后据此避免重复推送。
       ack.N 保持原来的纯 id（兼容老教师端解析），session 另开 ack.N.s。 */
    char key[16];
    for (int i = 0; i < a.recentN; i++) {
        _snprintf(key, sizeof(key), "ack.%d", i);
        key[sizeof(key) - 1] = '\0';
        lms_msg_add_int(&m, key, (long long)a.recent[i].id);
        if (a.recent[i].session) {
            _snprintf(key, sizeof(key), "ack.%d.s", i);
            key[sizeof(key) - 1] = '\0';
            lms_msg_add_int(&m, key, (long long)a.recent[i].session);
        }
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
        /* 设置变了（教师机地址/端口/密钥）：由本线程断开，再按新配置重连 */
        if (InterlockedCompareExchange(&a.dropConn, 0, 0) != 0) {
            InterlockedExchange(&a.dropConn, 0);
            if (a.connected) {
                disconnect("settings changed");
            } else {
                a.nextRetry = 0;
                a.retryMs = AGENT_RETRY_MIN;
            }
        }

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
    a.ckDeadline = 0;

    /* 签到中重启：把上次没签完的状态接回来。UI 侧 lms_ui_init 也会读同一个
       文件把锁屏卡片恢复出来——这里只负责让 agent 恢复可回应的状态。 */
    {
        char rcls[32] = "", rname[32] = "", rsid[32] = "";
        int remain = 0;
        if (lms_agent_checkin_state(rcls, sizeof(rcls), rname, sizeof(rname),
                                    rsid, sizeof(rsid), &remain)) {
            a.inCheckin = true;
            strncpy(a.ckSid, rsid, sizeof(a.ckSid) - 1);
            a.ckSid[sizeof(a.ckSid) - 1] = '\0';
            strncpy(a.ckName, rname, sizeof(a.ckName) - 1);
            a.ckName[sizeof(a.ckName) - 1] = '\0';
            strncpy(a.ckCls, rcls, sizeof(a.ckCls) - 1);
            a.ckCls[sizeof(a.ckCls) - 1] = '\0';
            a.ckDeadline = time(NULL) + remain;
            LOG_INFO("lms: checkin state restored (%s %s, %d s left)",
                     rcls, rname, remain);
        }
    }
    InterlockedExchange(&a.dropConn, 0);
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
