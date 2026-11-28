#ifndef LMS_TEACHER_H
#define LMS_TEACHER_H

#include <windows.h>
#include <stdbool.h>
#include "config.h"
#include "task.h"
#include "lms_roster.h"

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
int  lms_teacher_send_cfg(const char** ips, int n, bool all, const char* payload);
int  lms_teacher_send_guard(const char** ips, int n, bool all, const char* payload);
void lms_teacher_result(int* cfg_total, int* cfg_ok, int* cfg_fail,
                        int* guard_total, int* guard_ok, int* guard_fail);

/* 名单 */
bool lms_teacher_roster_load(const char* path, char* err, int errcap);
bool lms_teacher_roster_paste(char* err, int errcap);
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
bool lms_teacher_export(const char* path, const char* cls, char* err, int errcap);
const char* lms_teacher_last_event(void);

/* 本机某个可用 IPv4（教师端做时间源时用） */
int  lms_teacher_local_ip(char* out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_TEACHER_H */
