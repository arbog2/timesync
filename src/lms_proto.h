#ifndef LMS_PROTO_H
#define LMS_PROTO_H

/* 机房管理的协议常量与进程内消息号。
   传输层是 TCP，帧格式是 4 字节大端长度 + UTF-8 文本；文本里的第一个
   非空行是消息类型，其余行是 key=value。没有 JSON、没有第三方库。 */

#define LMS_VER              "1.0.0"
#define LMS_PROTO_VER        1
#define LMS_DEFAULT_PORT     8900
#define LMS_MAX_FRAME        (64 * 1024)
#define LMS_MAX_PEERS        256
#define LMS_MAX_ROSTER       1024
#define LMS_MAX_TITLE        96
#define LMS_MAX_BODY         1800
#define LMS_MAX_UI_DATA      8192
#define LMS_ACK_KEEP         8
#define LMS_HEARTBEAT_SEC    10
#define LMS_OFFLINE_MS       30000

/* 进程内：学生端 agent → 主窗口（UI 线程） */
#define WM_LMS_NOTIFY        (WM_APP + 110)
#define WM_LMS_CFG_APPLIED   (WM_APP + 111)

/* 学生端 → 教师端 */
#define LMS_T_HELLO          "HELLO"
#define LMS_T_PONG           "PONG"
#define LMS_T_MSG_ACK        "MSG_ACK"
#define LMS_T_CFG_ACK        "CFG_ACK"
#define LMS_T_GUARD_ACK      "GUARD_ACK"
#define LMS_T_CHECKIN_REQ    "CHECKIN_REQ"
#define LMS_T_EVT            "EVT"

/* 教师端 → 学生端 */
#define LMS_T_HELLO_OK       "HELLO_OK"
#define LMS_T_HELLO_ERR      "HELLO_ERR"
#define LMS_T_PING           "PING"
#define LMS_T_MSG            "MSG"
#define LMS_T_MSG_CLEAR      "MSG_CLEAR"
#define LMS_T_CFG_SET        "CFG_SET"
#define LMS_T_GUARD_SET      "GUARD_SET"
#define LMS_T_CHECKIN_START  "CHECKIN_START"
#define LMS_T_CHECKIN_RESULT "CHECKIN_RESULT"
#define LMS_T_CHECKIN_STOP   "CHECKIN_STOP"
#define LMS_T_KICK           "KICK"

/* 签到状态（教师端 peer.checkin 与学生端导出共用） */
#define LMS_CK_NONE          0   /* 未签到 */
#define LMS_CK_DONE          1   /* 已签到 */
#define LMS_CK_ABSENT        2   /* 缺勤 */
#define LMS_CK_NOROSTER      3   /* 不在名单 */

/* 消息送达状态 */
#define LMS_MS_NONE          0
#define LMS_MS_SENT          1
#define LMS_MS_CONFIRMED     2

typedef enum {
    LMS_UI_MSG = 1,
    LMS_UI_MSG_CLEAR,
    LMS_UI_CHECKIN_START,
    LMS_UI_CHECKIN_RESULT,
    LMS_UI_CHECKIN_STOP,
    LMS_UI_CFG_SET,
    LMS_UI_GUARD_SET
} lms_ui_kind_t;

/* 主窗口收到的一条 UI 任务。用 PostMessage 投递，UI 线程负责 free。 */
typedef struct {
    int  kind;
    unsigned int id;
    int  ok;
    int  need_ack;
    int  deadline_sec;
    char title[LMS_MAX_TITLE];
    char body[LMS_MAX_BODY];
    char cls[32];
    char name[32];
    char sid[32];
    char data[LMS_MAX_UI_DATA];   /* CFG_SET / GUARD_SET 原始 payload */
} lms_ui_msg_t;

#endif /* LMS_PROTO_H */
