#ifndef NETGUARD_H
#define NETGUARD_H

#include <windows.h>
#include <stdbool.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 网络防护（"禁止打开网络设置"）

   机房/考场里最省事的破坏方式不是改时间，而是在"网络连接"面板里把网卡
   禁用、或者把 IP 改成别的网段——两下点击，整台机器就掉线，而且现场
   看上去像"网线坏了"。这里用三层手段把这个入口封住：

     1) 策略层（block_ui）
        HKLM\SOFTWARE\Policies\Microsoft\Windows\Network Connections 下写
        官方 ADMX 值：NC_LanConnect/NC_LanProperties/... = 0 表示禁止。
        另写 NC_EnableAdminProhibits = 1，否则这些禁止对管理员不生效。
        "网络连接"面板据此把启用/禁用、属性、修复菜单全部置灰。

     2) 守护层（reenable_adapters）
        策略只管 UI，管不住 devcon、设备管理器、netsh、脚本。这里轮询设备树，
        发现物理网卡处于 DN_HAS_PROBLEM + CM_PROB_DISABLED 就调
        DIF_PROPERTYCHANGE/DICS_ENABLE 拉回来。

     3) 还原层（restore_address）
        启动时给每张有 IPv4 地址的网卡拍快照（IP/掩码/网关/DNS/DHCP），
        之后发现被改了就按快照写回。DHCP 网卡只在"DHCP 被改成静态"时才干预，
        不跟 DHCP 续租抢地址。

   全部动作都需要管理员/SYSTEM。非提权进程只能探测，写策略/启用设备会失败
   并在日志里留 err=5。策略键带 LANTimeSyncOwner 属主标记，卸载/关闭时只删
   自己写的值，不碰域 GPO 下发的内容。 */

/* 写入策略（含隐藏设置页）。block_ui=false 时是空操作。返回是否全部成功。 */
bool netguard_policy_apply(bool block_ui, bool hide_settings);

/* 撤掉本程序写入的策略值（只删带属主标记的那份）。 */
bool netguard_policy_remove(void);

/* 策略值当前是否全部在位且为"禁止"。 */
bool netguard_policy_present(void);

/* 策略键下是否有本程序的属主标记（即这份策略是我们写的）。 */
bool netguard_policy_owned(void);

/* 守护线程：cfgPath 用于定期回读配置文件，使界面上的开关能在服务进程里
   生效（服务与 GUI 是两个进程、两份内存副本）。 */
void netguard_start(config_t* cfg, const char* cfgPath);
void netguard_stop(void);
bool netguard_running(void);

typedef struct {
    bool policy;        /* 策略值当前是否在位（任一 hive 齐全即算） */
    bool owned;         /* 策略是否由本程序写入 */
    bool hklm;          /* HKLM 那份在位：机器级标记 + Machine 级策略 */
    bool hkuser;        /* 当前用户 hive 那份在位：决定"网络连接"面板是否变灰 */
    bool running;       /* 守护线程是否在跑 */
    int  adapters;      /* 探测到的网卡数（在用 + 被禁用） */
    int  disabled;      /* 当前处于禁用态的网卡数 */
    int  recoveries;    /* 累计拉回次数 */
    int  drifts;        /* 累计配置还原次数 */
    char last[192];     /* 最近一次动作描述（UTF-8） */
} netguard_status_t;

/* 取状态。policy/owned 每次实时读注册表（几次 RegQueryValueEx，代价可忽略），
   其余字段来自守护线程缓存的计数。 */
void netguard_status(netguard_status_t* out);

/* 只读探测：当前网卡总数与被禁用数。1~3ms，供界面刷新用。 */
void netguard_probe(int* total, int* disabled);

/* 一次性应用：写策略 + 把当前已被禁用的网卡拉回来，然后返回（不常驻）。
   供提权子进程 --netlock-apply 使用；持续守护由服务或提权 GUI 的守护线程负责。
   不建配置快照（基线必须来自干净状态，短命进程看到的可能就是被改坏的值）。 */
bool netguard_apply_now(const config_t* cfg);

/* 自检：在 HKCU 的临时子键上验证"写值 → 校验 → 删值"整条链路，
   返回是否全部通过。只验证逻辑，不碰真实策略位置（那里需要提权）。 */
bool netguard_selftest(void);

/* 一次性修复：只做"把被禁用的网卡拉回来"这一件事（不写策略、不建快照）。
   供提权子进程 --netlock-fix 使用：中完整性的托盘/界面进程没有改设备状态的权限
   （DIF_PROPERTYCHANGE 会返回 err=5），只能靠提权子进程代劳。 */
bool netguard_fix_now(void);

#ifdef __cplusplus
}
#endif

#endif /* NETGUARD_H */
