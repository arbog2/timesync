/* netguard.c -- 网络防护：策略锁 + 自愈守护
 *
 * 三层手段的取舍见 netguard.h 的注释。这里只强调几个必须在实现里守住的点：
 *
 *  - 判"网卡被禁用"必须看设备树状态（DN_HAS_PROBLEM + CM_PROB_DISABLED），
 *    不能看"接口列表里没有它"：拔掉网线、无线未连接、媒体断开时接口仍然存在，
 *    只是 OperStatus=IfOperStatusDown。用后者判会误判成"被禁用"，
 *    然后对着一个本来正常的网卡反复 DICS_ENABLE，日志里刷屏、网卡真断。
 *  - 恢复用 DIF_PROPERTYCHANGE + DICS_ENABLE；只打 DICS_FLAG_GLOBAL 在部分
 *    机型上重启后又回到禁用，所以紧接着再打一次 DICS_FLAG_CONFIGSPECIFIC。
 *  - 策略键写了 NC_EnableAdminProhibits=1。不加这一条，NC_Lan* 的禁止只对
 *    标准用户生效，管理员登录照样能改——机房里装机器的人往往就是管理员。
 *  - HKLM\SOFTWARE\Policies 是 WOW64 重定向键：32 位进程写进去落在
 *    WOW6432Node，64 位的 ncpa.cpl 读另一份。x86 包装在 64 位系统上时，
 *    只写自己那一侧 → 闸门对面板不可见 → 管理员账号下整套禁止被整个跳过，
 *    而界面还显示"已锁住"。机器级两个视图都要写、都要读。
 *  - 自己写的策略带 LANTimeSyncOwner 标记。卸载/关闭时只删带标记的值，
 *    绝不整键删除：域 GPO 或安全基线也往这个键写同样的值，删掉它等于
 *    毁掉别人的策略（而且下个 90 分钟 GPO 刷新又回来，谁都说不清是谁干的）。
 *  - 守护线程每 15 秒回读一次配置文件。服务和 GUI 是两个进程、两份内存副本，
 *    界面上关掉"网络防护"后，服务若不回读就会一直把策略写回去。
 */

#define UNICODE
#define _UNICODE
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

#include "netguard.h"
#include "util.h"

/* 这些宏正常由 setupapi.h / cfgmgr32.h 给出；这里兜一手，
   免得换了 SDK 版本或开了 WIN32_LEAN_AND_MEAN 之后编译不过。 */
#ifndef NCF_PHYSICAL
#define NCF_PHYSICAL 0x00000004
#endif
#ifndef NCF_VIRTUAL
#define NCF_VIRTUAL  0x00000001
#endif
#ifndef CM_PROB_DISABLED
#define CM_PROB_DISABLED 0x00000016
#endif
#ifndef DN_HAS_PROBLEM
#define DN_HAS_PROBLEM 0x00000400
#endif

/* ---------------- 常量 ---------------- */

#define NG_POL_KEY   L"SOFTWARE\\Policies\\Microsoft\\Windows\\Network Connections"
#define NG_POL_MARK  L"LANTimeSyncOwner"
#define NG_POL_MARKV L"LAN Time Sync"

/* 官方 ADMX 内部名（Network Connections.admx）。0 = 禁止。
   逐条对应"网络连接"面板里的一项操作：
     NC_LanConnect            右键"启用/禁用"
     NC_LanProperties         右键"属性"
     NC_LanChangeProperties   属性页里的可改项
     NC_AddRemoveComponents   属性里增删客户端/服务/协议
     NC_AllowAdvancedTCPIPConfig  TCP/IP 高级设置（老资料里写作 NC_TcpIpAdvanced，
                             这个值名在 ADMX 里根本不存在，写了也没人读）
     NC_RenameLanConnection   重命名
     NC_PersonalFirewallConfig 个人防火墙配置
     NC_ShowSharedAccessUI    共享访问 UI */
static const WCHAR* const kDenyValues[] = {
    L"NC_LanConnect",
    L"NC_LanProperties",
    L"NC_LanChangeProperties",
    L"NC_AddRemoveComponents",
    L"NC_AllowAdvancedTCPIPConfig",
    L"NC_RenameLanConnection",
    L"NC_PersonalFirewallConfig",
    L"NC_ShowSharedAccessUI",
};
#define NG_DENY_COUNT (sizeof(kDenyValues) / sizeof(kDenyValues[0]))

/* 老版本写过、但 ADMX 里根本不存在的值名。只参与"撤"、不参与"是否在位"：
   当年写它的人以为能锁 TCP/IP 高级设置，其实没人读，删掉纯属打扫。 */
static const WCHAR* const kLegacyValues[] = { L"NC_TcpIpAdvanced" };
#define NG_LEGACY_COUNT (sizeof(kLegacyValues) / sizeof(kLegacyValues[0]))

/* Win10/11"设置"里的网络页。SettingsPageVisibility 是用户级策略，
   所以按 hive 逐个写（见 spv_apply_hive）。 */
static const WCHAR* const kSpvValue =
    L"hide:network-status;network-wifi;network-ethernet;network-dialup;"
    L"network-vpn;network-proxy;network-airplanemode;network-mobilehotspot;"
    L"network-wificalling;network-cellular";
#define NG_SPV_SUBKEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"
#define NG_SPV_NAME   L"SettingsPageVisibility"

#define NG_MAX_SNAP 24
#define NG_POLICY_RECHECK_MS 30000   /* 策略被改掉后多久写回 */
#define NG_CONFIG_RELOAD_MS  15000   /* 回读配置文件的周期 */
#define NG_RETRY_GAP_MS      10000   /* 同一张网卡两次还原尝试的最小间隔 */

/* ---------------- 小工具 ---------------- */

static void sw_printf(WCHAR* buf, size_t cap, const WCHAR* fmt, ...) {
    if (!buf || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, cap - 1, fmt, ap);
    va_end(ap);
    buf[cap - 1] = L'\0';
}

static void w2u8(const WCHAR* w, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap - 1, NULL, NULL);
    out[cap - 1] = '\0';
}

static void u82w(const char* s, WCHAR* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = L'\0';
    if (!s) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap - 1);
    out[cap - 1] = L'\0';
}

static void fmt_ip4(DWORD a, WCHAR* out, size_t cap) {
    sw_printf(out, cap, L"%u.%u.%u.%u",
              (unsigned)(a & 0xFFu), (unsigned)((a >> 8) & 0xFFu),
              (unsigned)((a >> 16) & 0xFFu), (unsigned)((a >> 24) & 0xFFu));
}

/* ---------------- netsh ---------------- */

static bool ng_run_netsh(const WCHAR* args) {
    WCHAR exe[MAX_PATH] = L"";
    util_build_sys_bin_path(L"netsh.exe", exe, MAX_PATH);
    if (!exe[0]) return false;

    WCHAR cmd[MAX_PATH + 768];
    sw_printf(cmd, MAX_PATH + 768, L"\"%s\" %s", exe, args);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    ZeroMemory(&pi, sizeof pi);

    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        LOG_WARN("netguard: netsh spawn failed err=%lu", GetLastError());
        return false;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = 1;
    if (w == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);   /* 超时不再留僵子进程（与 startup 一致） */
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (w != WAIT_OBJECT_0) {
        LOG_WARN("netguard: netsh did not finish within 20s");
        return false;
    }
    if (code != 0) {
        LOG_WARN("netguard: netsh exit=%lu args=%ls", code, args);
        return false;
    }
    return true;
}

/* ---------------- 策略层 ---------------- */

/* HKLM\SOFTWARE\Policies 是 WOW64 重定向的键（和 HKCU\Software\Classes 一样按视图分家）：
   32 位进程写 HKLM\SOFTWARE\Policies\... 实际落在 WOW6432Node 下，64 位的
   ncpa.cpl 读的是另一份。于是出现最难查的那种现场——界面显示"已锁住
   （机器 + 当前用户）"，面板里右键照样能禁用：机器级那份写进了 32 位视图，
   而 NC_EnableAdminProhibits 读不到就意味着管理员账号下整套禁止被整个跳过
   （微软在策略说明里写死了这条：闸门不生效时对管理员无效）。
   Win7 机房最容易踩：装的是 x86 包，系统是 64 位。
   所以机器级策略两个视图都写、也两个视图都读。 */
static REGSAM ng_hklm_view(bool view32) {
    if (!util_is_wow64()) return 0;   /* 32 位系统只有一份，不需要也不认这些标志 */
    return view32 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
}

/* 按视图删键：RegDeleteKeyW 只删"本进程那一侧"，另一侧会留下一个没有值的空键。
   RegDeleteKeyExW 自 Vista 起才有，动态取地址，取不到就退回普通版。 */
typedef LONG (WINAPI *NgRegDeleteKeyExW)(HKEY, LPCWSTR, REGSAM, DWORD);
static void pol_delete_key_viewed(HKEY root, const WCHAR* sub, REGSAM view) {
    if (view) {
        HMODULE adv = GetModuleHandleW(L"advapi32.dll");
        NgRegDeleteKeyExW fn = adv
            ? (NgRegDeleteKeyExW)(void*)GetProcAddress(adv, "RegDeleteKeyExW") : NULL;
        if (fn) { fn(root, sub, view, 0); return; }
    }
    RegDeleteKeyW(root, sub);
}

/* 策略值在某个 hive 里是否齐全（8 个禁止值 = 0 且管理员闸门 = 1）。 */
static bool pol_hive_present_view(HKEY root, const WCHAR* sub, REGSAM view) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS)
        return false;
    bool ok = true;
    for (size_t i = 0; i < NG_DENY_COUNT && ok; i++) {
        DWORD v = 1, sz = sizeof v, type = 0;
        if (RegQueryValueExW(k, kDenyValues[i], NULL, &type, (LPBYTE)&v, &sz) != ERROR_SUCCESS ||
            type != REG_DWORD || v != 0)
            ok = false;
    }
    if (ok) {
        DWORD v = 0, sz = sizeof v, type = 0;
        if (RegQueryValueExW(k, L"NC_EnableAdminProhibits", NULL, &type, (LPBYTE)&v, &sz) != ERROR_SUCCESS ||
            type != REG_DWORD || v != 1)
            ok = false;
    }
    RegCloseKey(k);
    return ok;
}

static bool pol_hive_owned_view(HKEY root, const WCHAR* sub, REGSAM view) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS)
        return false;
    WCHAR buf[128] = L"";
    DWORD sz = sizeof buf, type = 0;
    LONG rc = RegQueryValueExW(k, NG_POL_MARK, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(k);
    return rc == ERROR_SUCCESS && type == REG_SZ && buf[0] != L'\0';
}

/* 机器级：两个视图任一份齐全都算在位（升级前用 32 位包写过的机器，
   只在 WOW6432Node 里有一份，不能因此判成"未生效"）。 */
static bool pol_hive_present(HKEY root, const WCHAR* sub) {
    if (root != HKEY_LOCAL_MACHINE) return pol_hive_present_view(root, sub, 0);
    if (pol_hive_present_view(root, sub, ng_hklm_view(false))) return true;
    return util_is_wow64() && pol_hive_present_view(root, sub, ng_hklm_view(true));
}

static bool pol_hive_owned(HKEY root, const WCHAR* sub) {
    if (root != HKEY_LOCAL_MACHINE) return pol_hive_owned_view(root, sub, 0);
    if (pol_hive_owned_view(root, sub, ng_hklm_view(false))) return true;
    return util_is_wow64() && pol_hive_owned_view(root, sub, ng_hklm_view(true));
}

bool netguard_policy_present(void) {
    if (pol_hive_present(HKEY_LOCAL_MACHINE, NG_POL_KEY)) return true;
    /* 只写了用户级（没提权、或服务还没跑）时也算在位：那份对当前用户是生效的。 */
    return pol_hive_present(HKEY_CURRENT_USER, NG_POL_KEY);
}

bool netguard_policy_owned(void) {
    if (pol_hive_owned(HKEY_LOCAL_MACHINE, NG_POL_KEY)) return true;
    return pol_hive_owned(HKEY_CURRENT_USER, NG_POL_KEY);
}

/* 系统账户的 hive 不是"某个人的配置"，写进去没有任何可见效果，还会让
   遍历计数看起来像成功。跳过它们。 */
static bool ng_is_service_sid(const WCHAR* sid) {
    return _wcsicmp(sid, L"S-1-5-18") == 0
        || _wcsicmp(sid, L"S-1-5-19") == 0
        || _wcsicmp(sid, L"S-1-5-20") == 0;
}

typedef int (*NgHiveFn)(HKEY root, const WCHAR* sub, bool remove);

/* 把一次写/删应用到"当前用户 + 所有已加载的用户 hive"。
   服务以 SYSTEM 跑时 HKCU 指向 SYSTEM 自己的配置，只有遍历 HKEY_USERS
   才能覆盖到真正登录的那个人——这是用户级策略必须付出的代价。
   回调返回 1=有改动 0=没动 -1=出错。 */
static void ng_for_each_user_hive(const WCHAR* sub, bool remove, NgHiveFn fn,
                                  int* changed, int* errors) {
    int ch = 0, er = 0;
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_USERS, L"", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        WCHAR sid[256];
        DWORD idx = 0;
        while (true) {
            DWORD clen = (DWORD)(sizeof(sid) / sizeof(WCHAR));
            if (RegEnumKeyExW(hk, idx++, sid, &clen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (sid[0] == L'.') continue;
            size_t n = wcslen(sid);
            if (n > 8 && _wcsicmp(sid + n - 8, L"_Classes") == 0) continue;
            if (ng_is_service_sid(sid)) continue;
            WCHAR s[512];
            sw_printf(s, 512, L"%s\\%s", sid, sub);
            int r = fn(HKEY_USERS, s, remove);
            if (r > 0) ch++; else if (r < 0) er++;
        }
        RegCloseKey(hk);
    }
    int r = fn(HKEY_CURRENT_USER, sub, remove);
    if (r > 0) ch++; else if (r < 0) er++;
    if (changed) *changed = ch;
    if (errors)  *errors  = er;
}

/* 逐 hive 写 SettingsPageVisibility。
   只在该值"不存在"或"已经等于我们写的值"时写入：已经有别的值（域 GPO、
   安全基线、装机脚本）时保持原样并记一条 warn。这里宁可少隐藏一个设置页，
   也不要覆盖别人的策略——那种故障事后完全查不出来。 */
static int spv_apply_hive(HKEY root, const WCHAR* sub, bool remove) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) != ERROR_SUCCESS) {
        if (remove) return 0;   /* 撤的时候不一定有键，正常 */
        if (RegCreateKeyExW(root, sub, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                            NULL, &k, NULL) != ERROR_SUCCESS)
            return -1;
    }

    WCHAR cur[1024] = L"";
    DWORD sz = sizeof cur, type = 0;
    LONG rc = RegQueryValueExW(k, NG_SPV_NAME, NULL, &type, (LPBYTE)cur, &sz);
    bool exists = (rc == ERROR_SUCCESS && type == REG_SZ && cur[0] != L'\0');

    int ret = 0;
    if (remove) {
        if (exists && wcscmp(cur, kSpvValue) == 0) {
            if (RegDeleteValueW(k, NG_SPV_NAME) == ERROR_SUCCESS) ret = 1;
            else ret = -1;
        }
    } else if (!exists) {
        if (RegSetValueExW(k, NG_SPV_NAME, 0, REG_SZ, (const BYTE*)kSpvValue,
                           (DWORD)((wcslen(kSpvValue) + 1) * sizeof(WCHAR))) == ERROR_SUCCESS)
            ret = 1;
        else
            ret = -1;
    } else if (wcscmp(cur, kSpvValue) != 0) {
        LOG_WARN("netguard: SettingsPageVisibility already set by someone else, left untouched");
    }
    RegCloseKey(k);
    return ret;
}

/* 当前进程用户 + 所有已加载的用户 hive（服务以 SYSTEM 跑时只有后者能覆盖到
   真正登录的账号；未加载的 hive 遍历不到，这是 Windows 的硬限制）。 */
static void spv_apply_all(bool remove) {
    int changed = 0, errors = 0;
    ng_for_each_user_hive(NG_SPV_SUBKEY, remove, spv_apply_hive, &changed, &errors);
}

/* ---------------- 策略值（用户级） ---------------- */

/* 写/删某个 hive 里的 Network Connections 策略值组。
   这组策略在 ADMX 里是 class="User"，标准的生效位置就是
   HKCU\Software\Policies\Microsoft\Windows\Network Connections。
   只写 HKLM 时，非域机器上的 ncpa.cpl 根本不看那份，表现就是
   "日志说写成功了，但面板照旧能禁用网卡"。
   view 只在机器级用得上（见 ng_hklm_view），用户 hive 传 0。

   覆盖判断：只有"我们自己留过记号"，或者"值本来不存在/已经等于要写的值"
   才写；别人（域 GPO、装机脚本）下发的不同取值保持原样并记 warn。 */
static int pol_apply_hive_view(HKEY root, const WCHAR* sub, bool remove, REGSAM view) {
    HKEY k = NULL;
    DWORD disp = 0;
    LONG rc;
    if (remove) {
        /* 撤的时候只开不建：镜像视图本来就没有这个键，RegCreateKey 会凭空
           造一个空键出来，后来排查的人看到会以为这里被写过。 */
        rc = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | view, &k);
    } else {
        rc = RegCreateKeyExW(root, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | view,
                             NULL, &k, &disp);
    }
    if (rc != ERROR_SUCCESS) {
        if (remove) return 0;              /* 撤的时候键不存在是正常情况 */
        SetLastError((DWORD)rc);
        return -1;
    }

    bool ours = false;
    WCHAR mark[128] = L"";
    DWORD sz = sizeof mark, type = 0;
    if (RegQueryValueExW(k, NG_POL_MARK, NULL, &type, (LPBYTE)mark, &sz) == ERROR_SUCCESS &&
        type == REG_SZ && mark[0] != L'\0')
        ours = true;

    if (remove) {
        if (!ours) {
            /* 别人的策略组里一个字节都不动：删掉域下发的禁止项，比不生效严重后果大得多 */
            RegCloseKey(k);
            return 0;
        }
        int ret = 0;
        for (size_t i = 0; i < NG_DENY_COUNT; i++) {
            LONG d = RegDeleteValueW(k, kDenyValues[i]);
            if (d == ERROR_SUCCESS) ret = 1;
            else if (d != ERROR_FILE_NOT_FOUND) ret = -1;
        }
        if (RegDeleteValueW(k, L"NC_EnableAdminProhibits") == ERROR_SUCCESS) ret = 1;
        for (size_t i = 0; i < NG_LEGACY_COUNT; i++)
            RegDeleteValueW(k, kLegacyValues[i]);
        RegDeleteValueW(k, NG_POL_MARK);
        RegCloseKey(k);
        pol_delete_key_viewed(root, sub, view);   /* 非空会失败，正合意 */
        return ret;
    }

    int ret = 0;
    DWORD zero = 0;
    for (size_t i = 0; i < NG_DENY_COUNT; i++) {
        DWORD v = 0xFFFFFFFF, vsz = sizeof v, t = 0;
        bool has = (RegQueryValueExW(k, kDenyValues[i], NULL, &t, (LPBYTE)&v, &vsz) == ERROR_SUCCESS
                    && t == REG_DWORD);
        if (has && v != 0 && !ours) {
            LOG_WARN("netguard: %ls set to %lu by another policy; left untouched",
                     kDenyValues[i], (unsigned long)v);
            continue;
        }
        if (RegSetValueExW(k, kDenyValues[i], 0, REG_DWORD, (const BYTE*)&zero, sizeof zero) == ERROR_SUCCESS)
            ret = 1;
        else
            ret = -1;
    }

    /* 这条是"让上面那些限制也对管理员生效"的闸门。必须为 1，
       否则管理员账号下整套禁止形同虚设——所以这里即使发现别人设成 0 也纠正过来。 */
    DWORD one = 1;
    DWORD cur = 0xFFFFFFFF, csz = sizeof cur, ct = 0;
    if (RegQueryValueExW(k, L"NC_EnableAdminProhibits", NULL, &ct, (LPBYTE)&cur, &csz) == ERROR_SUCCESS &&
        ct == REG_DWORD && cur != 1 && !ours)
        LOG_WARN("netguard: NC_EnableAdminProhibits was 0; forcing to 1 so admins are also bound");
    if (RegSetValueExW(k, L"NC_EnableAdminProhibits", 0, REG_DWORD, (const BYTE*)&one, sizeof one) == ERROR_SUCCESS)
        ret = 1;
    else
        ret = -1;

    if (RegSetValueExW(k, NG_POL_MARK, 0, REG_SZ, (const BYTE*)NG_POL_MARKV,
                       (DWORD)((wcslen(NG_POL_MARKV) + 1) * sizeof(WCHAR))) != ERROR_SUCCESS)
        LOG_WARN("netguard: owner mark write failed on %ls", sub);
    RegCloseKey(k);
    return ret;
}

/* 用户 hive 用的简化入口：视图只有一份，不需要 view 参数。 */
static int pol_apply_hive(HKEY root, const WCHAR* sub, bool remove) {
    return pol_apply_hive_view(root, sub, remove, 0);
}

/* 机器级策略：两个 WOW64 视图都写（删也一样）。
   只写自己那一边，另一边就看不见——x86 包在 64 位系统上写 HKLM，
   64 位的 ncpa.cpl 读不到，管理员闸门等于没设。
   返回值沿用 pol_apply_hive 的约定：1=有改动 0=没动 -1=出错。 */
static int pol_apply_machine(bool remove) {
    int best = 0;
    int r = pol_apply_hive_view(HKEY_LOCAL_MACHINE, NG_POL_KEY, remove, ng_hklm_view(false));
    if (r > 0) best = 1;
    else if (r < 0) { best = -1; SetLastError(GetLastError()); }
    if (util_is_wow64()) {
        int r2 = pol_apply_hive_view(HKEY_LOCAL_MACHINE, NG_POL_KEY, remove, ng_hklm_view(true));
        if (r2 > 0) best = 1;
        else if (r2 < 0 && best == 0) best = -1;
    }
    return best;
}

bool netguard_policy_apply(bool block_ui, bool hide_settings) {
    if (!block_ui) return true;

    /* HKLM 那份留着有两个用处：Machine 级的几条（个人防火墙、共享访问、网桥/NLA）
       确实读这里；另外它是"这台机器装了本程序"的标记，便于排查。
       注意 Policies 键按 WOW64 视图分家，必须两边都写（见 ng_hklm_view）。 */
    int changed = 0, errors = 0;
    LONG rc = ERROR_SUCCESS;
    int r = pol_apply_machine(false);
    if (r > 0) changed++; else if (r < 0) { errors++; rc = (LONG)GetLastError(); }

    /* 真正让"启用/禁用"变灰的是用户级那份。 */
    int uChanged = 0, uErrors = 0;
    ng_for_each_user_hive(NG_POL_KEY, false, pol_apply_hive, &uChanged, &uErrors);
    changed += uChanged;
    errors += uErrors;
    if (uErrors > 0)
        LOG_WARN("netguard: %d user hive(s) rejected the policy (need admin token; "
                 "a UAC-filtered admin cannot write HKCU\\Software\\Policies)", uErrors);

    bool ok = (errors == 0 && changed > 0);
    if (ok) {
        LOG_INFO("netguard: policy applied (%u values; %d hive(s) written: HKLM + user hives)",
                 (unsigned)NG_DENY_COUNT + 1, changed);
    } else if (errors > 0) {
        LOG_WARN("netguard: policy apply failed (err=%ld). Not elevated?", rc);
        /* 把错误码放回去：LOG_WARN 自己会调一堆 API，GetLastError 早被冲掉了，
           调用方（提权子进程）拿到的会是 0，日志里就成了"failed err=0"——
           排查时最误导人的一种输出。 */
        SetLastError((DWORD)rc ? (DWORD)rc : ERROR_ACCESS_DENIED);
    }

    if (hide_settings) {
        spv_apply_all(false);
        LOG_INFO("netguard: settings pages hidden for loaded user hives");
    }
    return ok;
}

bool netguard_policy_remove(void) {
    /* 先撤"隐藏设置页"：它写的是用户 hive，权限要求比 HKLM 低，
       HKLM 失败时也不至于留下一个藏起来的网络页让人找不到入口。 */
    spv_apply_all(true);

    int changed = 0, errors = 0;
    int r = pol_apply_machine(true);
    if (r > 0) changed++; else if (r < 0) errors++;

    int uChanged = 0, uErrors = 0;
    ng_for_each_user_hive(NG_POL_KEY, true, pol_apply_hive, &uChanged, &uErrors);
    changed += uChanged;
    errors += uErrors;

    if (changed == 0 && errors == 0)
        LOG_INFO("netguard: no netguard-owned policy found, nothing to remove");
    else
        LOG_INFO("netguard: policy removed (%d hive(s); %d error(s))", changed, errors);
    return errors == 0;
}

/* ---------------- 设备树：禁用检测与恢复 ---------------- */

/* 伪网卡/隧道适配器：被禁用是它们的正常状态，硬"恢复"只会在设备管理器里
   凭空长出一堆虚拟设备。按名字前缀排掉，比读 NCF_* 特征字可靠得多。 */
static bool ng_is_pseudo_adapter(const WCHAR* n) {
    static const WCHAR* kSkip[] = {
        L"WAN Miniport", L"Microsoft Kernel Debug", L"Microsoft 6to4",
        L"Teredo", L"ISATAP", L"RAS Async", L"Direct Parallel",
        L"Microsoft Wi-Fi Direct", L"Microsoft Hosted Network",
    };
    if (!n || !n[0]) return true;
    for (size_t i = 0; i < sizeof kSkip / sizeof kSkip[0]; i++) {
        size_t len = wcslen(kSkip[i]);
        if (_wcsnicmp(n, kSkip[i], len) == 0) return true;
    }
    return false;
}

/* 枚举 Net 类设备，统计（可选：修复）处于"被禁用"状态的物理网卡。
   返回处于禁用态的数量；*fixed 返回本次拉回的数量。 */
static bool s_wow64Warned = false;

static int ng_scan_disabled(bool act, int* fixed, char* last, size_t lastCap) {
    GUID guids[4];
    DWORD ng = 0;
    if (!SetupDiClassGuidsFromNameW(L"Net", guids, 4, &ng) || ng == 0) {
        LOG_DEBUG("netguard: SetupDiClassGuidsFromName(Net) failed err=%lu", GetLastError());
        return 0;
    }
    HDEVINFO h = SetupDiGetClassDevsW(&guids[0], NULL, NULL, DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) {
        LOG_DEBUG("netguard: SetupDiGetClassDevs failed err=%lu", GetLastError());
        return 0;
    }

    int disabled = 0;
    int done = 0;
    SP_DEVINFO_DATA dd;
    ZeroMemory(&dd, sizeof dd);
    dd.cbSize = sizeof dd;

    for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &dd); i++) {
        ULONG status = 0, problem = 0;
        if (CM_Get_DevNode_Status(&status, &problem, dd.DevInst, 0) != CR_SUCCESS) continue;
        if (!(status & DN_HAS_PROBLEM)) continue;
        if (problem != CM_PROB_DISABLED) continue;

        /* 只认真网卡：WAN Miniport / Teredo / 隧道适配器被禁用是正常的。
           注意 SPDRP_CHARACTERISTICS 在 Win11 上常常取不到（ERROR_INVALID_DATA），
           原来"读不到就 continue"等于把整个自愈功能废掉——这里改成"读不到就按名字
           判断"，NCF 特征字只作为加分项。 */
        DWORD chars = 0;
        bool haveChars = SetupDiGetDeviceRegistryPropertyW(h, &dd, SPDRP_CHARACTERISTICS,
                                                           NULL, (PBYTE)&chars,
                                                           sizeof chars, NULL) != FALSE;

        WCHAR name[128] = L"";
        if (!SetupDiGetDeviceRegistryPropertyW(h, &dd, SPDRP_FRIENDLYNAME, NULL,
                                              (PBYTE)name, sizeof name, NULL))
            SetupDiGetDeviceRegistryPropertyW(h, &dd, SPDRP_DEVICEDESC, NULL,
                                              (PBYTE)name, sizeof name, NULL);
        if (!name[0]) sw_printf(name, 128, L"[devinst %lu]", (unsigned long)dd.DevInst);

        /* Win7 的 NDIS5/6 老驱动经常把 SPDRP_CHARACTERISTICS 写成 0：
           既不标 NCF_PHYSICAL 也不标 NCF_VIRTUAL。原来"没有 PHYSICAL 就跳过"
           会把真网卡全漏掉——表现就是"被禁用 0 张、禁用网卡拦不住"，
           而 Win10 驱动普遍置了 PHYSICAL，所以那边正常。
           改成：只有明确标了 VIRTUAL（且没同时标 PHYSICAL）才跳过，
           其余一律交给名字表兜底（WAN Miniport / Teredo 那些）。 */
        if (haveChars && (chars & NCF_VIRTUAL) && !(chars & NCF_PHYSICAL)) {
            LOG_DEBUG("netguard: skip virtual adapter %ls (chars=0x%lx)", name, chars);
            continue;
        }
        if (ng_is_pseudo_adapter(name)) continue;

        disabled++;
        if (!name[0]) sw_printf(name, 128, L"[devinst %lu]", (unsigned long)dd.DevInst);

        if (!act) continue;

        /* 32 位进程在 64 位 Windows 上改不了设备状态：SetupAPI 的
           DIF_PROPERTYCHANGE 直接返回 ERROR_IN_WOW64(0xE0000235)，因为 64 位的
           设备安装器没法被 32 位代码在本进程里加载。这里连试都不试——试了
           只会把真正的原因埋进"err=3758096949"这种数字里，看着像权限问题。
           上层拿到 fixed=0 会去拉 64 位的 timesync.exe 代劳。 */
        if (util_is_wow64()) {
            char nm8[128];
            w2u8(name, nm8, sizeof nm8);
            if (last && lastCap) {
                _snprintf(last, lastCap,
                          "网卡被禁用（32 位程序改不了 64 位系统上的设备状态）：%s", nm8);
                last[lastCap - 1] = '\0';
            }
            if (!s_wow64Warned) {
                s_wow64Warned = true;
                LOG_WARN("netguard: 32-bit build on 64-bit Windows cannot change device state "
                         "(ERROR_IN_WOW64); handing the job to the 64-bit exe");
            }
            continue;
        }

        LOG_INFO("netguard: adapter disabled, re-enabling: %ls (chars=%s0x%lx)",
                 name, haveChars ? "" : "n/a,", chars);

        SP_PROPCHANGE_PARAMS p;
        ZeroMemory(&p, sizeof p);
        p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        p.StateChange = DICS_ENABLE;
        p.Scope = DICS_FLAG_GLOBAL;
        p.HwProfile = 0;

        bool okDev = false;
        if (SetupDiSetClassInstallParamsW(h, &dd, (SP_CLASSINSTALL_HEADER*)&p, sizeof p)) {
            if (SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, h, &dd)) okDev = true;
            else LOG_WARN("netguard: DIF_PROPERTYCHANGE(global) failed for %ls err=%lu", name, GetLastError());
        }
        /* 再打一次配置档级：只做全局启用时，部分机型重启后又回到禁用状态 */
        p.Scope = DICS_FLAG_CONFIGSPECIFIC;
        if (SetupDiSetClassInstallParamsW(h, &dd, (SP_CLASSINSTALL_HEADER*)&p, sizeof p))
            SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, h, &dd);

        if (okDev) {
            done++;
            char nm8[128];
            w2u8(name, nm8, sizeof nm8);
            if (last && lastCap) {
                _snprintf(last, lastCap, "已恢复被禁用的网卡：%s", nm8);
                last[lastCap - 1] = '\0';
            }
            LOG_INFO("netguard: adapter re-enabled: %s", nm8);
        } else {
            char nm8[128];
            w2u8(name, nm8, sizeof nm8);
            if (last && lastCap) {
                _snprintf(last, lastCap, "恢复网卡失败（需要管理员）：%s", nm8);
                last[lastCap - 1] = '\0';
            }
        }
    }

    SetupDiDestroyDeviceInfoList(h);
    if (fixed) *fixed = done;
    return disabled;
}

/* ---------------- 配置快照与还原 ---------------- */

typedef struct {
    bool  used;
    char  guid[64];      /* AdapterName：在 IP_ADAPTER_ADDRESSES 里是 ANSI 的 "{GUID}" 串，
                            照抄即可，别当宽字符转——转错了就永远匹配不上适配器，
                            "配置被改了就还原"会静默失效 */
    WCHAR name[128];     /* 友好名（netsh 用），非 ASCII 在中文系统上是常态 */
    bool  dhcp;
    DWORD ip, mask, gw;
    DWORD dns[2];
    DWORD tried;         /* 上次还原尝试的 tick，用于节流 */
} ng_snap_t;

static ng_snap_t s_snap[NG_MAX_SNAP];

static IP_ADAPTER_ADDRESSES* ng_get_adapters(void) {
    ULONG size = 16 * 1024;
    for (int i = 0; i < 4; i++) {
        IP_ADAPTER_ADDRESSES* aa = (IP_ADAPTER_ADDRESSES*)malloc(size);
        if (!aa) return NULL;
        ULONG rc = GetAdaptersAddresses(AF_INET,
                                        GAA_FLAG_INCLUDE_GATEWAYS |
                                        GAA_FLAG_SKIP_ANYCAST |
                                        GAA_FLAG_SKIP_MULTICAST,
                                        NULL, aa, &size);
        if (rc == NO_ERROR) return aa;
        free(aa);
        if (rc != ERROR_BUFFER_OVERFLOW) return NULL;
    }
    return NULL;
}

static DWORD mask_from_prefix(ULONG plen) {
    ULONG m = 0;
    if (plen >= 32) m = 0xFFFFFFFFu;
    else if (plen > 0) m = 0xFFFFFFFFu << (32 - plen);
    return htonl(m);
}

/* 从一条适配器记录里取出我们关心的字段。没有 IPv4 地址时返回 false
   （此时不纳入快照：无线未连接、刚插上网线还没 DHCP 好，都属于"没配置",
   拿它当基线会把"以后分配到的地址"当成篡改）。 */
static bool snap_fill_from_adapter(const IP_ADAPTER_ADDRESSES* a, ng_snap_t* s) {
    IP_ADAPTER_UNICAST_ADDRESS* ua = a->FirstUnicastAddress;
    if (!ua || !ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET)
        return false;

    ZeroMemory(s, sizeof *s);
    s->used = true;
    strncpy(s->guid, a->AdapterName, 63);
    s->guid[63] = '\0';
    if (a->FriendlyName && a->FriendlyName[0]) {
        wcsncpy(s->name, a->FriendlyName, 127);
        s->name[127] = L'\0';
    } else {
        /* 没有 FriendlyName 时退回到 GUID 串：netsh 也认得这个标识 */
        u82w(a->AdapterName, s->name, 128);
    }

    s->dhcp = (a->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
    s->ip   = ((const struct sockaddr_in*)ua->Address.lpSockaddr)->sin_addr.S_un.S_addr;
    s->mask = mask_from_prefix(ua->OnLinkPrefixLength);

    /* 用 IP_ADAPTER_GATEWAY_ADDRESS / IP_ADAPTER_DNS_SERVER_ADDRESS 这两个
       版本无关的别名：_LH / _XP 后缀的结构体在 Vista 之后是两套定义，
       直接写死后缀会在另一个目标版本上变成指针类型不匹配。 */
    for (PIP_ADAPTER_GATEWAY_ADDRESS g = a->FirstGatewayAddress; g; g = g->Next) {
        if (g->Address.lpSockaddr && g->Address.lpSockaddr->sa_family == AF_INET) {
            s->gw = ((const struct sockaddr_in*)g->Address.lpSockaddr)->sin_addr.S_un.S_addr;
            break;
        }
    }
    int di = 0;
    for (PIP_ADAPTER_DNS_SERVER_ADDRESS d = a->FirstDnsServerAddress;
         d && di < 2; d = d->Next) {
        if (d->Address.lpSockaddr && d->Address.lpSockaddr->sa_family == AF_INET) {
            s->dns[di++] = ((const struct sockaddr_in*)d->Address.lpSockaddr)->sin_addr.S_un.S_addr;
        }
    }
    return true;
}

static void snap_capture(void) {
    ZeroMemory(s_snap, sizeof s_snap);
    IP_ADAPTER_ADDRESSES* aa = ng_get_adapters();
    if (!aa) {
        LOG_WARN("netguard: GetAdaptersAddresses failed, no baseline captured");
        return;
    }
    int k = 0;
    for (IP_ADAPTER_ADDRESSES* a = aa; a && k < NG_MAX_SNAP; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (snap_fill_from_adapter(a, &s_snap[k])) k++;
    }
    LOG_INFO("netguard: baseline captured for %d adapter(s)", k);
    free(aa);
}

static bool snap_restore(const ng_snap_t* s) {
    WCHAR cmd[MAX_PATH + 512];
    WCHAR ip[24], mask[24], gw[24], dns[24];
    bool ok = true;

    if (s->dhcp) {
        /* DHCP 网卡只在"被改成静态"时才走到这里：回到 DHCP 即可，
           地址具体是多少交给 DHCP 服务器，不硬写回旧地址（那会和租约打架）。 */
        sw_printf(cmd, MAX_PATH + 512, L"interface ipv4 set address name=\"%s\" source=dhcp", s->name);
        if (!ng_run_netsh(cmd)) ok = false;
        sw_printf(cmd, MAX_PATH + 512, L"interface ipv4 set dnsservers name=\"%s\" source=dhcp", s->name);
        ng_run_netsh(cmd);
        return ok;
    }

    fmt_ip4(s->ip, ip, 24);
    fmt_ip4(s->mask, mask, 24);
    if (s->gw) {
        fmt_ip4(s->gw, gw, 24);
        sw_printf(cmd, MAX_PATH + 512, L"interface ipv4 set address name=\"%s\" static %s %s %s",
                  s->name, ip, mask, gw);
    } else {
        sw_printf(cmd, MAX_PATH + 512, L"interface ipv4 set address name=\"%s\" static %s %s",
                  s->name, ip, mask);
    }
    if (!ng_run_netsh(cmd)) ok = false;

    if (s->dns[0]) {
        fmt_ip4(s->dns[0], dns, 24);
        sw_printf(cmd, MAX_PATH + 512, L"interface ipv4 set dnsservers name=\"%s\" static %s primary",
                  s->name, dns);
        ng_run_netsh(cmd);
    }
    return ok;
}

/* 比对快照与当前配置；act=true 时执行还原。返回发现漂移的网卡数。 */
static int snap_check(bool act, char* last, size_t lastCap) {
    if (!s_snap[0].used) return 0;

    IP_ADAPTER_ADDRESSES* aa = ng_get_adapters();
    if (!aa) return 0;

    int hits = 0;
    for (int i = 0; i < NG_MAX_SNAP; i++) {
        ng_snap_t* s = &s_snap[i];
        if (!s->used) continue;

        IP_ADAPTER_ADDRESSES* cur = NULL;
        for (IP_ADAPTER_ADDRESSES* a = aa; a; a = a->Next) {
            if (a->AdapterName && strcmp(a->AdapterName, s->guid) == 0) { cur = a; break; }
        }
        /* 网卡此刻不在列表里：多半正被禁用或网线拔了。
           前者交给"启用恢复"，后者不该当成配置篡改。 */
        if (!cur) continue;

        ng_snap_t c;
        if (!snap_fill_from_adapter(cur, &c)) continue;

        bool drift;
        if (s->dhcp != c.dhcp) {
            drift = true;   /* DHCP <-> 静态 被切换 */
        } else if (s->dhcp) {
            continue;       /* 都在 DHCP：地址变化是续租/换服务器，不干预 */
        } else {
            drift = (s->ip != c.ip || s->mask != c.mask || s->gw != c.gw ||
                     s->dns[0] != c.dns[0] || s->dns[1] != c.dns[1]);
        }
        if (!drift) continue;

        hits++;
        char nm8[128];
        w2u8(s->name, nm8, sizeof nm8);

        if (last && lastCap) {
            _snprintf(last, lastCap, "网卡配置被修改：%s（已回滚）", nm8);
            last[lastCap - 1] = '\0';
        }
        LOG_WARN("netguard: adapter config drift detected on %s", nm8);

        if (!act) continue;
        DWORD now = GetTickCount();
        if (s->tried && (now - s->tried) < NG_RETRY_GAP_MS) continue;  /* 节流 */
        s->tried = now;
        if (snap_restore(s)) LOG_INFO("netguard: adapter config restored on %s", nm8);
        else LOG_WARN("netguard: adapter config restore FAILED on %s", nm8);
    }
    free(aa);
    return hits;
}

/* ---------------- 只读探测 ---------------- */

/* 在用的网卡数（有 IPv4 地址且链路 up）。快照/探测/守护三处都要这个口径，
   抽出来避免三份循环各自漂移。 */
static int ng_count_up(void) {
    int up = 0;
    IP_ADAPTER_ADDRESSES* aa = ng_get_adapters();
    if (!aa) return 0;
    for (IP_ADAPTER_ADDRESSES* a = aa; a; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (a->OperStatus != IfOperStatusUp) continue;
        if (!a->FirstUnicastAddress) continue;
        up++;
    }
    free(aa);
    return up;
}

void netguard_probe(int* total, int* disabled) {
    int dis = ng_scan_disabled(false, NULL, NULL, 0);
    if (total) *total = ng_count_up() + dis;
    if (disabled) *disabled = dis;
}

/* 一次性应用：给提权子进程（--netlock-apply）用。
   只做"写策略 + 把当前已被禁用的网卡拉回来"，然后调用方就直接退出——
   持续守护交给服务（SYSTEM）或提权的 GUI 那份守护线程。
   道理很实际：再起一个没有界面、用户看不见的常驻进程，
   既没法关也没法看状态，只会变成僵尸。

   注意这里**不**建配置快照：快照是"基线"，必须来自没被改坏的状态；
   一个新的短命进程此刻看到的可能就是被改过的配置，拿它当基线去还原
   等于把篡改固化下来。还原只由常驻进程（先有干净基线）负责。 */
bool netguard_apply_now(const config_t* cfg) {
    if (!cfg) return false;
    bool ok = true;
    if (cfg->netlock_block_ui) {
        ok = netguard_policy_apply(true, cfg->netlock_hide_settings);
        if (!ok) {
            /* 后面还有一次网卡扫描，它会把 GetLastError 顶掉；先把策略层的
               错误码存下来，最后原样放回去给调用方（提权子进程的退出码）。 */
            DWORD e = GetLastError();
            if (cfg->netlock_reenable) ng_scan_disabled(true, NULL, NULL, 0);
            SetLastError(e);
            return false;
        }
    }
    if (cfg->netlock_reenable) {
        int fixed = 0;
        char last[192] = "";
        int dis = ng_scan_disabled(true, &fixed, last, sizeof last);
        LOG_INFO("netguard: one-shot scan, %d disabled adapter(s), %d restored", dis, fixed);
    }
    return ok;
}

/* 一次性修复：只干"把被禁用的网卡拉回来"。中完整性进程（没提权的托盘/界面）
   改设备状态会被拒（DIF_PROPERTYCHANGE 返回 err=5），所以这条路必须由提权子进程
   （--netlock-fix）来走。 */
bool netguard_fix_now(void) {
    if (util_is_wow64()) {
        /* 走到这里说明 --netlock-fix 是被 32 位包执行的（自己拉自己，或人手跑）。
           读设备状态是允许的（只查不改），先看清有没有活儿；有活儿也只能说清
           为什么干不了，别再让日志里出现 ERROR_IN_WOW64。 */
        int dis = ng_scan_disabled(false, NULL, NULL, 0);
        if (dis == 0) {
            LOG_INFO("netguard: one-shot fix, 0 disabled adapter(s)");
            return true;
        }
        LOG_WARN("netguard: 32-bit build cannot change device state on 64-bit Windows "
                 "(ERROR_IN_WOW64); run the 64-bit timesync.exe instead");
        return false;
    }
    int fixed = 0;
    char last[192] = "";
    int dis = ng_scan_disabled(true, &fixed, last, sizeof last);
    LOG_INFO("netguard: one-shot fix, %d disabled adapter(s), %d restored%s%s",
             dis, fixed, last[0] ? " | " : "", last);
    return dis == 0 || fixed > 0;
}

/* 自检：在 HKCU 下一个临时键上跑一遍"写值 → 校验 → 删值 → 收键"，
   验证逐 hive 的写入逻辑本身是通的。用临时子键而不是真的
   HKCU\Software\Policies，是因为后者在 UAC 过滤的管理员令牌下是拒绝写入的
   （Administrators 组在过滤令牌里是 deny-only），拿它做自检只会得到一个和
   真实问题无关的"失败"。真实写入必须在提权进程里做，这一点无法自检。 */
bool netguard_selftest(void) {
    static const WCHAR kTmpRoot[] = L"Software\\LANTimeSyncSelfTest";
    static const WCHAR kSub[]     = L"Software\\LANTimeSyncSelfTest\\Network Connections";
    bool ok = true;

    RegDeleteKeyW(HKEY_CURRENT_USER, kSub);
    RegDeleteKeyW(HKEY_CURRENT_USER, kTmpRoot);

    int w = pol_apply_hive(HKEY_CURRENT_USER, kSub, false);
    bool present = pol_hive_present(HKEY_CURRENT_USER, kSub);
    bool owned   = pol_hive_owned(HKEY_CURRENT_USER, kSub);
    LOG_INFO("netguard selftest: write=%d present=%d owned=%d", w, (int)present, (int)owned);
    if (w <= 0 || !present || !owned) ok = false;

    int d = pol_apply_hive(HKEY_CURRENT_USER, kSub, true);
    bool gone = !pol_hive_present(HKEY_CURRENT_USER, kSub) && !pol_hive_owned(HKEY_CURRENT_USER, kSub);
    LOG_INFO("netguard selftest: remove=%d gone=%d", d, (int)gone);
    if (d <= 0 || !gone) ok = false;

    RegDeleteKeyW(HKEY_CURRENT_USER, kTmpRoot);
    LOG_INFO("netguard selftest: %s", ok ? "OK" : "FAILED");
    return ok;
}

/* ---------------- 守护线程 ---------------- */

static volatile LONG s_stop = 0;
static volatile LONG s_run = 0;
static HANDLE        s_thread = NULL;
static config_t*     s_cfg = NULL;
static char          s_cfgPath[MAX_PATH] = "";
static netguard_status_t s_stat;   /* recoveries/drifts/last，由线程写、UI 读 */

void netguard_status(netguard_status_t* out) {
    if (!out) return;
    ZeroMemory(out, sizeof *out);
    util_state_lock();
    *out = s_stat;
    util_state_unlock();
    /* 策略与属主每次实时读：UAC 提权子进程写完策略后，界面 1 秒内就能看到
       "已生效"，不需要等守护线程轮询。 */
    out->policy = netguard_policy_present();
    out->owned  = netguard_policy_owned();
    out->hklm   = pol_hive_present(HKEY_LOCAL_MACHINE, NG_POL_KEY);
    out->hkuser = pol_hive_present(HKEY_CURRENT_USER, NG_POL_KEY);
    out->running = (InterlockedCompareExchange(&s_run, 0, 0) != 0);
}

bool netguard_running(void) {
    return InterlockedCompareExchange(&s_run, 0, 0) != 0;
}

static void stat_add(int rec, int drift, const char* last) {
    util_state_lock();
    s_stat.recoveries += rec;
    s_stat.drifts     += drift;
    if (last && last[0]) {
        strncpy(s_stat.last, last, sizeof(s_stat.last) - 1);
        s_stat.last[sizeof(s_stat.last) - 1] = '\0';
    }
    util_state_unlock();
}

/* 提权代劳：中完整性进程改设备状态会被拒（DIF_PROPERTYCHANGE → err=5），
   于是自己拉一个提权的 --netlock-fix 子进程去拉网卡。20 秒最多一次：
   既防日志刷屏，也防用户在 UAC 弹窗上点了取消之后被反复弹。 */
static DWORD s_lastFixSpawn = 0;
static bool  s_pendingFix   = false;   /* 已请求提权子进程恢复，等下一轮核对结果 */
static bool  s_noX64Helper  = false;   /* 已经为"找不到 64 位包"报过一次，别刷屏 */

/* 读 PE 头判断是不是 AMD64 映像。只用 CreateFile + 两次 ReadFile，
   不引入 imagehlp（那会给 32 位包多背一个导入项）。 */
static bool ng_pe_is_amd64(const WCHAR* path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;

    bool amd64 = false;
    DWORD got = 0;
    IMAGE_DOS_HEADER dos;
    if (ReadFile(f, &dos, sizeof dos, &got, NULL) && got == sizeof dos &&
        dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(f, dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
        DWORD sig = 0;
        IMAGE_FILE_HEADER fh;
        if (ReadFile(f, &sig, sizeof sig, &got, NULL) && got == sizeof sig &&
            sig == IMAGE_NT_SIGNATURE &&
            ReadFile(f, &fh, sizeof fh, &got, NULL) && got == sizeof fh)
            amd64 = (fh.Machine == IMAGE_FILE_MACHINE_AMD64);
    }
    CloseHandle(f);
    return amd64;
}

/* 找一个能改设备状态的 64 位 timesync.exe：先同目录，再上一级
   （x86 包常落在 bin\x86\ 里，64 位包在 bin\ 里）。 */
static bool ng_find_x64_exe(WCHAR* out, size_t cap) {
    WCHAR self[MAX_PATH] = L"";
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) return false;

    WCHAR dir[MAX_PATH];
    wcsncpy(dir, self, MAX_PATH - 1);
    dir[MAX_PATH - 1] = L'\0';
    WCHAR* slash = wcsrchr(dir, L'\\');
    if (!slash) return false;
    *slash = L'\0';

    static const WCHAR* const kNames[] = { L"timesync.exe", L"timesync_x64.exe" };
    for (int level = 0; level < 2; level++) {
        for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++) {
            WCHAR cand[MAX_PATH];
            sw_printf(cand, MAX_PATH, L"%ls\\%ls", dir, kNames[i]);
            if (_wcsicmp(cand, self) == 0) continue;        /* 就是自己，32 位 */
            if (ng_pe_is_amd64(cand)) {
                wcsncpy(out, cand, cap - 1);
                out[cap - 1] = L'\0';
                return true;
            }
        }
        slash = wcsrchr(dir, L'\\');
        if (!slash) break;
        *slash = L'\0';                                     /* 再往上一级 */
    }
    return false;
}

static void ng_spawn_elevated_fix(void) {
    DWORD now = GetTickCount();
    if (s_lastFixSpawn && (DWORD)(now - s_lastFixSpawn) < 20000) return;
    s_lastFixSpawn = now;

    WCHAR exe[MAX_PATH] = L"";
    bool helper = false;
    if (util_is_wow64()) {
        /* 自己改不了设备状态（ERROR_IN_WOW64），只能交给 64 位的兄弟进程。
           机房如果只铺了 x86 包，这一步会找不到人——那就把原因说清楚，
           别再让老师对着一串十六进制猜。 */
        if (!ng_find_x64_exe(exe, MAX_PATH)) {
            if (!s_noX64Helper) {
                s_noX64Helper = true;
                LOG_WARN("netguard: 32-bit build on 64-bit Windows cannot re-enable adapters, "
                         "and no 64-bit timesync.exe found beside it; install the 64-bit package");
            }
            return;
        }
        helper = true;
    } else if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) {
        return;
    }

    WCHAR params[MAX_PATH + 64] = L"";
    if (s_cfgPath[0]) {
        WCHAR wcfg[MAX_PATH] = L"";
        MultiByteToWideChar(CP_UTF8, 0, s_cfgPath, -1, wcfg, MAX_PATH);
        sw_printf(params, MAX_PATH + 64, L"--netlock-fix --config \"%ls\"", wcfg);
    } else
        wcscpy(params, L"--netlock-fix");

    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof sei);
    sei.cbSize       = sizeof sei;
    sei.fMask        = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb       = L"runas";
    sei.lpFile       = exe;
    sei.lpParameters = params;
    sei.nShow        = SW_HIDE;
    if (ShellExecuteExW(&sei))
        LOG_INFO("netguard: launched elevated --netlock-fix to re-enable the adapter%s",
                 helper ? " (64-bit helper)" : "");
    else
        LOG_WARN("netguard: elevated fix not started (err=%lu); adapter stays disabled",
                 GetLastError());
}

static void stat_set_counts(int adapters, int disabled) {
    util_state_lock();
    s_stat.adapters = adapters;
    s_stat.disabled = disabled;
    util_state_unlock();
}

static DWORD WINAPI guard_thread(LPVOID p) {
    (void)p;
    InterlockedExchange(&s_run, 1);
    LOG_INFO("netguard: guard thread started (cfg=%s)", s_cfgPath);

    config_t cfg;
    ZeroMemory(&cfg, sizeof cfg);
    util_state_lock();
    if (s_cfg) cfg = *s_cfg;
    util_state_unlock();
    bool haveCfg = true;

    snap_capture();

    DWORD start     = GetTickCount();
    DWORD lastPol   = start;
    DWORD lastReload = start;
    DWORD lastScan  = start;

    while (!InterlockedCompareExchange(&s_stop, 0, 0)) {
        Sleep(500);
        if (InterlockedCompareExchange(&s_stop, 0, 0)) break;

        DWORD now = GetTickCount();

        /* 回读配置文件：界面/服务两份内存副本，不回读就会出现
           "GUI 里关了网络防护，服务却一直把策略写回去"。 */
        if (now - lastReload >= NG_CONFIG_RELOAD_MS) {
            lastReload = now;
            config_t disk;
            if (s_cfgPath[0] && config_load(&disk, s_cfgPath)) {
                cfg = disk;
                haveCfg = true;
            }
        }
        if (!haveCfg) continue;

        if (!cfg.netlock_enabled) {
            /* 关掉之后要负责"擦干净"：否则关闭开关/卸载的机器上策略还留着，
               这是这类功能最容易出的售后事故（用户找不到网络设置）。
               只删带属主标记的那份，不动别人的策略。 */
            if (now - lastPol >= NG_POLICY_RECHECK_MS) {
                lastPol = now;
                if (netguard_policy_owned() && netguard_policy_present()) {
                    LOG_INFO("netguard: disabled by config, removing own policy");
                    netguard_policy_remove();
                    stat_add(0, 0, "已按配置解除网络防护策略");
                }
            }
            /* 关着也继续报网卡数：界面要让老师看到"现在有几张网卡、
               有几张被禁"，否则关掉后状态栏一片空白，看着像坏了。 */
            if (now - lastScan >= 5000) {
                lastScan = now;
                int dis = ng_scan_disabled(false, NULL, NULL, 0);
                stat_set_counts(ng_count_up() + dis, dis);
            }
            continue;
        }

        /* 每秒：网卡禁用检测（SetupDi 枚举 + 设备状态查询，约 1ms） */
        if (now - lastScan >= 1000) {
            lastScan = now;
            char lastBuf[192] = "";
            int fixed = 0;
            /* 没提权就别装模作样地去 DICS_ENABLE：DIF_PROPERTYCHANGE 必然
               返回 err=5，日志里每秒刷一条 WARN 只会把人往错方向带。检测照做，
               改设备状态这件事交给提权子进程（见下面的 ng_spawn_elevated_fix）。
               32 位包在 64 位系统上连提权也改不了（ERROR_IN_WOW64），
               同样交给 64 位兄弟进程——所以这里一并排除。 */
            bool canAct = cfg.netlock_reenable && util_is_elevated() && !util_is_wow64();
            /* act 与统计在同一次枚举里完成：分两遍枚举会让"刚拉回来的网卡"
               在本轮仍被算成禁用，状态栏数字要晚一秒才对。 */
            int dis = ng_scan_disabled(canAct, &fixed, lastBuf, sizeof lastBuf);
            stat_set_counts(ng_count_up() + dis, dis);
            if (fixed > 0) {
                stat_add(fixed, 0, lastBuf);
            } else if (s_pendingFix && dis == 0) {
                /* 上一轮请求了提权子进程，这一轮已经看不到被禁用的网卡：
                   恢复是那个子进程做的，本进程要替它记账，否则界面上
                   "已恢复禁用 0 次"会一直挂着，看着像没生效。 */
                s_pendingFix = false;
                stat_add(1, 0, "已恢复被禁用的网卡（提权代劳）");
            } else if (lastBuf[0]) {
                stat_add(0, 0, lastBuf);   /* 恢复失败也有话说 */
            }

            /* 检测到了却一张都没拉回来：本进程没管理员权限，或者
               是 32 位包跑在 64 位系统上（提权了也改不了设备状态）。
               两种都让 --netlock-fix 子进程去干——后者的子进程是 64 位的。 */
            if (cfg.netlock_reenable && dis > 0 && fixed == 0 &&
                (!util_is_elevated() || util_is_wow64())) {
                ng_spawn_elevated_fix();
                s_pendingFix = true;
                stat_add(0, 0, "检测到网卡被禁用，已请求管理员权限恢复");
            }
        }

        /* 每秒：配置漂移检查（只在开着还原时才枚举） */
        if (cfg.netlock_restore_cfg) {
            char lastBuf[192] = "";
            int hits = snap_check(true, lastBuf, sizeof lastBuf);
            if (hits > 0) stat_add(0, hits, lastBuf);
        }

        /* 每 30 秒：策略自愈（被 GPO/还原软件/手工删掉后写回） */
        if (now - lastPol >= NG_POLICY_RECHECK_MS) {
            lastPol = now;
            if (cfg.netlock_block_ui && !netguard_policy_present()) {
                /* 中完整性进程（没提权的托盘）写不了 HKLM\...\Policies，
                   也不能写被 UAC 过滤的 HKCU\Software\Policies。别每 30 秒
                   刷一条注定失败的 WARN，只在有权限的上下文里报。 */
                if (util_is_elevated()) LOG_WARN("netguard: policy vanished, re-applying");
                if (netguard_policy_apply(true, cfg.netlock_hide_settings))
                    stat_add(0, 0, "策略被清除，已自动写回");
                else if (util_is_elevated())
                    stat_add(0, 0, "策略写回失败（需要管理员）");
            }
        }
    }

    InterlockedExchange(&s_run, 0);
    LOG_INFO("netguard: guard thread stopped");
    return 0;
}

void netguard_start(config_t* cfg, const char* cfgPath) {
    if (InterlockedCompareExchange(&s_run, 0, 0)) {
        s_cfg = cfg;   /* 已在跑：只更新配置指针 */
        return;
    }
    s_cfg = cfg;
    if (cfgPath) {
        strncpy(s_cfgPath, cfgPath, sizeof(s_cfgPath) - 1);
        s_cfgPath[sizeof(s_cfgPath) - 1] = '\0';
    }
    InterlockedExchange(&s_stop, 0);
    ZeroMemory(&s_stat, sizeof s_stat);
    s_thread = CreateThread(NULL, 0, guard_thread, NULL, 0, NULL);
    if (!s_thread) {
        LOG_ERROR("netguard: CreateThread failed err=%lu", GetLastError());
        return;
    }
    LOG_INFO("netguard: start requested");
}

void netguard_stop(void) {
    if (!s_thread) return;
    InterlockedExchange(&s_stop, 1);
    DWORD w = WaitForSingleObject(s_thread, 5000);
    if (w != WAIT_OBJECT_0)
        LOG_WARN("netguard: guard thread did not stop within 5s");
    CloseHandle(s_thread);
    s_thread = NULL;
    InterlockedExchange(&s_run, 0);
}
