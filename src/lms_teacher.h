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
} lms_peer_info_t;

bool lms_teacher_start(HWND notify, config_t* cfg, task_state_t* state,
                       const char* cfgPath);
void lms_teacher_stop(void);
bool lms_teacher_running(void);

int  lms_teacher_snapshot(lms_peer_info_t* out, int cap);
int  lms_teacher_online_count(void);
DWORD lms_teacher_version(void);

/* all=true 时忽略 ips；否则只发给列表里的 IP。返回实际入队人数。 */
int  lms_teacher_send_msg(const char** ips, int n, bool all,
                          const char* title, const char* body, bool need_ack);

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
