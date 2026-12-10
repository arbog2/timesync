#ifndef LMS_TEACHER_H
#define LMS_TEACHER_H

#include <windows.h>
#include <stdbool.h>
#include "config.h"
#include "task.h"
#include "lms_roster.h"
#include "lms_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char ip[46];
    char host[64];
    char user[64];
    char cls[32];
    char name[32];
    char sid[32];
    bool online;
    bool in_roster;
    bool checkin_sent;
    int  msg_state;        /* LMS_MS_* */
    int  checkin;          /* LMS_CK_* */
    int  cfg_state;        /* 0 无 1 待确认 2 成功 3 失败 */
    int  guard_state;
    long long offset_ms;
    DWORD last_rx;
    char cfg_info[96];
    char guard_info[96];
    /* 批量更新：界面按这三项显示"这台机器现在什么情况" */
    char build[32];
    char arch[8];
    int  upd_state;        /* LMS_UPD_* */
    int  upd_pct;
    char upd_info[96];
    /* 批量重启 / 关机 / 唤醒：同一套状态机，靠 power_kind 区分 */
    int  reboot_state;     /* LMS_RB_* */
    int  power_kind;       /* LMS_PWR_REBOOT / LMS_PWR_SHUTDOWN / LMS_PWR_WOL */
    char reboot_info[96];
    /* 批量执行脚本：scr_info 是拼好的摘要（状态+退出码+一句话原因），
       界面第 8 列直接显示，完整输出 v1 不回传。 */
    int  scr_state;        /* LMS_SCR_* */
    int  scr_pct;
    int  scr_exit;
    char scr_info[160];
    char mac[LMS_MAC_STR_LEN];   /* 空 = 还没拿到，唤醒会跳过并提示 */
} lms_peer_info_t;

bool lms_teacher_start(HWND notify, config_t* cfg, task_state_t* state,
                       const char* cfgPath);
void lms_teacher_stop(void);
bool lms_teacher_running(void);

int  lms_teacher_snapshot(lms_peer_info_t* out, int cap);
int  lms_teacher_online_count(void);
DWORD lms_teacher_version(void);

/* all=true 时忽略 ips；否则只发给列表里的 IP。返回实际入队人数。
   sticky=true 发的是常驻消息：不阻断、不需要确认，学生端右下角一直显示，
   直到教师端撤回（挂多久都能撤）。 */
int  lms_teacher_send_msg(const char** ips, int n, bool all,
                          const char* title, const char* body, bool need_ack,
                          bool sticky);

/* 富文本消息的载荷：RTF 正文 + 最多 6 张 PNG 图片。
   函数内部对 rtf 和 png 都做深拷贝，调用方可以立即释放自己的缓冲。 */
typedef struct {
    const char*                rtf;
    int                        rtf_len;
    int                        img_n;
    struct {
        const unsigned char*   png;
        int                   len;
        int                   w, h;
    } img[LMS_MAX_MSG_IMG];
} lms_teacher_rich_t;

/* 发富文本消息。rich 为 NULL 时按纯文本发送（此时 plain 必填）。
   对不认识 richmsg 的老客户端自动降级成纯文本。返回实际入队人数，
   负值是错误码：-1 服务未启动；-2 参数非法；-3 RTF 超限。 */
int  lms_teacher_send_rich(const char** ips, int n, bool all,
                           const char* title, const lms_teacher_rich_t* rich,
                           const char* plain, bool need_ack, bool sticky);

/* 上一次发送里因为客户端不支持而被降级成纯文本的台数。界面用它提示老师。 */
int  lms_teacher_rich_degraded(void);

/* 最近一条发送记录（给界面的撤回按钮/状态行用）。
   state 为 LMS_REC_*；counters 是各目标的实时汇总。没有记录时返回 false。 */
typedef struct {
    unsigned id;
    int   state;
    bool  need_ack;
    bool  all;
    char  title[LMS_MAX_TITLE];
    DWORD sent_at;
    int   total;      /* 目标数 */
    int   waiting;    /* 已下发/撤回中，还没结果 */
    int   done;       /* 撤回已确认送达 */
    int   acked;      /* 学生早就点过确认 */
    int   offline;    /* 撤回时不在线 */
    int   timeout;    /* 撤回没回执，可能仍在显示 */
} lms_msg_info_t;

bool lms_teacher_last_msg(lms_msg_info_t* out);

/* 撤回最近一条发送。
   返回发出的撤回帧数（>=0）；-1 没有可撤回的记录；-2 已过可撤回窗口；
   -3 目标都已确认（卡片早关了，撤回没有意义）。幂等：已撤过返回 0。 */
int  lms_teacher_recall_last(void);

/* 常驻消息：还有没有一条挂在学生端（显示中/撤回中）。
   有的话「撤回」按钮优先撤它，状态行也改显示它的状态。 */
bool lms_teacher_pin_active(void);
/* 撤回常驻消息。返回值同 recall_last。 */
int  lms_teacher_recall_pin(void);
int  lms_teacher_send_cfg(const char** ips, int n, bool all, const char* payload);
int  lms_teacher_send_guard(const char** ips, int n, bool all, const char* payload);
void lms_teacher_result(int* cfg_total, int* cfg_ok, int* cfg_fail,
                        int* guard_total, int* guard_ok, int* guard_fail);

/* 批量更新。
   下发前按每台机器上报的 arch 自动挑包（x64/x86 各挂一个），
   版本更高、无 update 能力位、架构不符的都跳过并记下原因。
   allow_same=true 时版本相同的目标也下发（强制覆盖安装），用于统一刷机；
   false 时同版本跳过，界面提示"已是最新"。
   返回排上队的台数；-1 没有登记任何包；-2 包文件读不了。 */
int  lms_teacher_update_start(const char** ips, int n, bool all, bool allow_same);
/* 只对"已下载待生效"的机器下发生效指令。学生端不会自己安装。返回下发台数。 */
int  lms_teacher_update_apply(const char** ips, int n, bool all);
/* 汇总：排上/待生效/已生效/失败/跳过 */
void lms_teacher_update_stats(int* total, int* ready, int* done, int* failed, int* skipped);

/* 批量执行脚本（两步式，与更新平行）。
   传送模式：start 登记文件并分块下发，学生端校验后停在 READY；
   本地模式：start_local 只记录学生机本地路径（不传文件），逐台标记待执行。
   两者都要求 script1 能力位 + 已 authed，未授权/过旧的记 SKIPPED 与原因。
   与批量更新互斥：任一边正在传送时另一边的 start 返回 -3。
   返回排上队的台数；-1 没有登记脚本/本地路径非法；-2 文件读不了；
   -3 更新正在传送。 */
int  lms_teacher_script_start(const char** ips, int n, bool all);
int  lms_teacher_script_start_local(const char** ips, int n, bool all,
                                    const char* local_path, const char* expect_sha256);
/* 第二步：对 READY（传送）/QUEUED（本地）的目标下发 EXEC。
   返回实际下发台数；-1 没有可执行的目标；-2 签到进行中。 */
int  lms_teacher_script_exec(const char** ips, int n, bool all,
                             int timeout_sec, const char* args);
/* 换模式/换文件时调用：清掉所有机器的脚本状态（传送中的发 ABORT）。 */
void lms_teacher_script_reset(void);
/* 汇总：待下发(含传送中)/已就绪/执行中/成功/失败/跳过 */
void lms_teacher_script_stats(int* pending, int* ready, int* running,
                              int* done, int* failed, int* skipped);

/* 批量重启（强制重启学生端进程，不动整机）。
   目标只算在线且声明了 reboot 能力的机器；没有该能力位的静默跳过，
   不算失败、不弹提示（第一版必须用批量更新先升一轮客户端）。
   签到进行中整体拒绝：返回 -2，界面据此把按钮置灰。
   返回实际下发台数；-1 没有在线目标；-2 签到进行中。 */
int  lms_teacher_reboot(const char** ips, int n, bool all);
/* 汇总：下发中 / 已重启 / 失败 / 跳过 */
void lms_teacher_reboot_stats(int* pending, int* done, int* failed, int* skipped);

/* 批量关机（整机断电停机，不是注销/休眠）。
   与 lms_teacher_reboot 同样的前置条件（签到中返回 -2、目标要在线），
   但要求 shutdownos 能力位；没声明的老客户端静默跳过。
   关机后机器不会自己回来，所以学生端 ack 成功即记为完成，不等重连。
   返回实际下发台数；-1 没有在线目标；-2 签到进行中。 */
int  lms_teacher_shutdown(const char** ips, int n, bool all);
/* 汇总：下发中 / 已关机 / 失败 / 跳过（只统计关机这条线） */
void lms_teacher_shutdown_stats(int* pending, int* done, int* failed, int* skipped);

/* 远程唤醒（Wake-on-LAN）。ips/macs 一一对应，由调用方（设备表）给：
   教师端重启后、机器还没上线也能唤醒，不依赖本进程见过它。
   只对离线目标生效，在线的直接跳过；签到不做拦截。
   学生端此时是关着的，没有任何报文交互，也没有回执——
   成功靠 180 秒内它自己发 HELLO 回来判定（状态变「已唤醒」）。
   mac 为空的记「缺 MAC」跳过。返回实际发出广播的台数。 */
int  lms_teacher_wol(const char* const* ips, const char* const* macs, int n);
/* 汇总：等待上线 / 已唤醒 / 失败 / 跳过（只统计唤醒这条线） */
void lms_teacher_wol_stats(int* pending, int* done, int* failed, int* skipped);
/* 立刻扫一遍邻居表，把缺的 MAC 补进 peer（关机/重启前会自动调用一次）。 */
void lms_teacher_capture_macs(void);

/* 名单 */
bool lms_teacher_roster_load(const char* path, char* err, int errcap);
bool lms_teacher_roster_paste(char* err, int errcap);
/* append=true 追加到现有名单（按 班级+学号 / 班级+IP 去重），false 整份替换。
   added/skipped 返回实际新增与跳过的条数。 */
bool lms_teacher_roster_load_mode(const char* path, bool append,
                                  int* added, int* skipped,
                                  char* err, int errcap);
bool lms_teacher_roster_paste_mode(bool append, int* added, int* skipped,
                                   char* err, int errcap);
/* 学生管理：按快照下标增删改，内部整表重写并同步库。 */
bool lms_teacher_roster_add(const lms_roster_row_t* row, char* err, int errcap);
bool lms_teacher_roster_update(int index, const lms_roster_row_t* row, char* err, int errcap);
bool lms_teacher_roster_remove(int index, char* err, int errcap);
int  lms_teacher_roster_count(void);
/* 按班级统计（cls 为空 = 全部），给教师端列表过滤用 */
int  lms_teacher_roster_class_count(const char* cls);
int  lms_teacher_online_class_count(const char* cls);
/* 当前上课班级：切换后在线机器的 IP→姓名/班级 按该班名单重新对应。 */
bool lms_teacher_set_class(const char* cls, bool* stopped);
void lms_teacher_cur_class(char* out, int cap);
int  lms_teacher_roster_snapshot(lms_roster_row_t* out, int cap);
int  lms_teacher_classes(char out[][32], int cap);
void lms_teacher_roster_default(char* out, int cap);

/* 签到 */
bool lms_teacher_attend_start(const char* cls, int deadline_sec, int* total,
                              char* err, int errcap);
void lms_teacher_attend_stop(void);
bool lms_teacher_attend_active(void);
void lms_teacher_attend_class(char* out, int cap);
int  lms_teacher_attend_stats(int* total, int* signed_n, int* online_n, int* absent_n);

/* 签到明细的一行：给界面「未到名单」用。 */
typedef struct {
    char name[32];
    char sid[32];
    char seat[16];
    char ip[46];
    int  state;            /* LMS_CK_* */
    int  online;
    char at[16];           /* 签到时间 HH:MM:SS，未签到为空 */
} lms_attend_row_t;

/* 按签到班级列出全部学生，并返回三组人数：已签到 / 未签到 / 缺席。
   out 传 NULL、cap 传 0 时只统计（界面每秒刷新用，不必分配 1024 行）。 */
int  lms_teacher_attend_rows(lms_attend_row_t* out, int cap,
                             int* signed_n, int* pending_n, int* absent_n);
bool lms_teacher_export(const char* path, const char* cls, char* err, int errcap);
const char* lms_teacher_last_event(void);

/* 本机某个可用 IPv4（教师端做时间源时用） */
int  lms_teacher_local_ip(char* out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_TEACHER_H */
