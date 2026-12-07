#ifndef LMS_AGENT_H
#define LMS_AGENT_H

#include <windows.h>
#include <stdbool.h>
#include "config.h"
#include "task.h"
#include "lms_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 学生端：连教师机、心跳、收消息/配置/签到指令。UI 相关动作都 PostMessage
   到主窗口，由 UI 线程处理（Windows 窗口只能在创建它的线程上操作）。 */
void lms_agent_start(HWND hwnd, config_t* cfg, task_state_t* state,
                     const char* cfgPath, HINSTANCE hInst);
void lms_agent_stop(void);
bool lms_agent_connected(void);

/* 学生端「机房设置」用：保存后立刻断开当前连接，按新地址/密钥重连 */
void lms_agent_reconnect(void);
/* 本机身份（机器名 / 主 IP），用于设置窗口展示 */
void lms_agent_identity(char* host, int hcap, char* ip, int icap);

/* 学生点了「确认」/「签到」。
   session 为该消息所属的教师端会话号（老的教师端不带时为 0），
   与 id 一起构成去重键：教师端重启后 id 会从 1 重来，只比 id 会把
   上一轮的旧消息误判成重复。 */
void lms_agent_ack(unsigned int id, unsigned int session);
/* 撤回回执：state 目前用 "revoked"。学生端按 id+session 关掉卡片后调用。 */
void lms_agent_ack_state(unsigned int id, unsigned int session, const char* state);
void lms_agent_checkin_req(void);

/* 在 UI 线程调用：应用教师端下发的配置 / 守护策略，并回 ACK */
void lms_agent_apply_cfg(const char* payload, char* err, int errcap);
void lms_agent_apply_guard(const char* payload, char* err, int errcap);
void lms_agent_ack_result(const char* type, bool ok, const char* err);

/* 当前签到状态（重连时教师端会重发，这里只用于日志/去重） */
bool lms_agent_in_checkin(void);

/* 读回上次没签完的签到（重启恢复用）。仍在有效期内返回 true，
   remain_sec 给出剩余秒数；过期或不存在返回 false，并顺手删掉过期文件。
   UI 线程用它决定要不要把锁屏卡片重新摆出来。 */
bool lms_agent_checkin_state(char* cls, int ccap, char* name, int ncap,
                             char* sid, int scap, int* remain_sec);

/* 整机重启没执行成功时由 UI 线程回报（无权限、系统拒绝）。
   教师端据此立刻标"重启失败"，不用等超时。 */
void lms_agent_reboot_failed(const char* reason);
/* 整机关机没执行成功时同上，回的是 SHUTDOWN_OS_ACK。 */
void lms_agent_shutdown_failed(const char* reason);

#ifdef __cplusplus
}
#endif

#endif /* LMS_AGENT_H */
