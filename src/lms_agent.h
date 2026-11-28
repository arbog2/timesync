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

/* 学生点了「确认」/「签到」 */
void lms_agent_ack(unsigned int id);
void lms_agent_checkin_req(void);

/* 在 UI 线程调用：应用教师端下发的配置 / 守护策略，并回 ACK */
void lms_agent_apply_cfg(const char* payload, char* err, int errcap);
void lms_agent_apply_guard(const char* payload, char* err, int errcap);
void lms_agent_ack_result(const char* type, bool ok, const char* err);

/* 当前签到状态（重连时教师端会重发，这里只用于日志/去重） */
bool lms_agent_in_checkin(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_AGENT_H */
