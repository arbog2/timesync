#ifndef CONFIG_H
#define CONFIG_H

#include <windows.h>
#include <stdbool.h>
#include <stddef.h>

/* ---- 机房管理：角色与链路 ----
   同一个 exe 既是学生端也是教师端，靠 [role] mode 决定。学生端只连出，
   教师端监听；两边共用同一份 config.ini 结构，教学参数下发也走它。 */
typedef enum {
    ROLE_STUDENT = 0,
    ROLE_TEACHER = 1
} app_role_t;

typedef struct {
    char host[128];          /* 教师机地址（学生端用） */
    int  port;               /* 默认 8900 */
    char token[64];          /* 共享密钥；空 = 不校验 */
    int  hb_sec;             /* 心跳间隔，默认 10 秒 */
} link_cfg_t;

/* ---- 进程守护 ----
   keep：必须保持运行的进程（退出即拉起），条目是全路径；
   block：禁止运行的进程，条目是 exe 名。两者都由教师端远程下发。 */
typedef struct {
    bool enabled;
    int  interval_ms;        /* 扫描周期，默认 1500 */
    int  keep_n;
    int  block_n;
    char keep[16][MAX_PATH];
    char block[32][64];
} guard_cfg_t;

typedef struct {
    char  server[128];       /* ntp server host or ip */
    int   port;
    int   interval_minutes;  /* regular resync interval */
    int   retry_seconds;     /* retry after a failed sync */
    int   timeout_ms;        /* udp rtt timeout */
    int   max_offset_ms;     /* offset beyond this -> correct; else skip */
    int   min_offset_ms;     /* offset below this -> skip set (hysteresis) */
    bool  force_enabled;     /* master switch from config */
    bool  force_flag;        /* true -> always SetSystemTime even if small */
    bool  service_enabled;   /* run as windows service instead of tray */
    bool  sync_on_start;     /* do an immediate sync at startup */
    bool  allow_large_offset;/* true -> allow year-scale jumps (bypass 24h sanity) */
    char  log_file[MAX_PATH];
    bool  log_enabled;
    int   log_level;

    /* ---- 桌面水印 ----
       在桌面右上角以黄色文字显示本机机器名，机房/考场里让学生一眼看出
       自己坐在哪台机器上。实现是 topmost + 点击穿透 + 不进任务栏的
       分层窗口，只挡视线、不挡操作。 */
    bool  watermark_enabled;
    char  watermark_text[160];   /* 空 = 直接用机器名；否则为模板，%COMPUTERNAME% 会被替换 */
    int   watermark_size;        /* 字高（像素）；<=0 = 按屏幕高度自动 */
    int   watermark_opacity;     /* 文字不透明度 0-255 */
    int   watermark_background;  /* 文字下方深色底衬的不透明度；0 = 纯文字无底衬 */
    bool  watermark_on_top;      /* false(默认)=贴桌面，只在桌面可见；
                                    true=永远置顶，盖在所有窗口之上 */

    /* ---- 网络防护（禁止打开网络设置）----
       机房/考场里学生把网卡禁用、或把 IP 改到别的网段，整台机器就掉线，
       现场看上去像"网线坏了"。这一组开关把"网络连接"面板里的启用/禁用与
       属性锁住，并在被改动后自动恢复。默认全关：它改的是系统级策略，
       不该在用户没点头的情况下替他打开。 */
    bool  netlock_enabled;       /* 总开关：关着时守护线程只统计不动作 */
    bool  netlock_block_ui;      /* 写 NC_* 策略：禁止启用/禁用网卡、禁止属性 */
    bool  netlock_hide_settings; /* 同时隐藏 Win10/11"设置"里的网络页 */
    bool  netlock_reenable;      /* 网卡被禁用后自动启用回来 */
    bool  netlock_restore_cfg;   /* 网卡 IP/掩码/网关/DNS 被改后按快照还原 */

    /* ---- 机房管理（新增段 [role] [link] [guard]）---- */
    app_role_t role;
    link_cfg_t link;
    guard_cfg_t guard;
} config_t;

/* defaults for missing keys */
void config_init_defaults(config_t* c);
/* parse ini file; returns true on success. file may be absent -> defaults. */
bool config_load(config_t* c, const char* path);

/* write a commented sample config (used by an install helper) */
void config_write_sample(const char* path);
/* 写一份带注释的默认配置；role 决定 [role]/[server]/[log] 的取值。成功返回 true。 */
bool config_write_default(const char* path, app_role_t role);
/* 解析 exe 同目录的配置文件（student.ini / teacher.ini）。
   不存在时按 role 自动创建；只接受 exe 同目录，不往 ProgramData 等别处放。
   created=true 表示这次新建了文件。 */
bool config_resolve_local(const char* fileName, app_role_t role,
                          char* out, size_t cap, bool* created);
/* save current config to path (atomic via .tmp + MoveFileEx) */
bool config_save(const config_t* c, const char* path);
/* wide-path variant (no ACP/UTF-8 loss); content bytes identical to config_save */
bool config_save_w(const config_t* c, const WCHAR* wpath);

#endif /* CONFIG_H */
