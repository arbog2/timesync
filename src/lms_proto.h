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
/* 学生端要重启以应用更新：由 UI 线程走正常退出流程，网络线程不能直接销毁窗口 */
#define WM_LMS_UPDATE_APPLY  (WM_APP + 112)
/* 教师端要求重启学生端：同样由 UI 线程执行（spawn 新实例后退出），
   网络线程不能直接 DestroyWindow。wParam 是错峰秒数。 */
#define WM_LMS_REBOOT        (WM_APP + 113)
/* 教师端要求关学生机：与 WM_LMS_REBOOT 同一条路径，只是最终调关机而不是重启。
   wParam 同样是错峰秒数。 */
#define WM_LMS_SHUTDOWN      (WM_APP + 114)

/* 学生端 → 教师端 */
#define LMS_T_HELLO          "HELLO"
/* 挑战应答第二趟：学生用共享密钥回 HMAC 证明自己，教师验毕才标记 authed。
   只有 authed 的连接能收更新包、配置、守护、关机重启等高危指令。 */
#define LMS_T_AUTH           "AUTH"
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
/* 常驻消息：不阻断、不需要学生确认，右下角置顶显示，直到教师端撤回。
   单独一个类型：老学生端不认识就直接丢弃，不会误当成一次消息弹确认框。 */
#define LMS_T_MSG_PIN        "MSG_PIN"
#define LMS_T_MSG_CLEAR      "MSG_CLEAR"
/* ---- 富文本消息 ----
   正文是 RTF（ASCII），图片是独立附件的 PNG，两者都按块拉取。
   单独一套帧类型：老学生端不认识会直接丢弃，不会把半截 RTF 当纯文本弹出来。
   分块沿用 UPD_ACK 的 stop-and-wait：教师端一次只推一块，学生端收完回
   MSG_RICH_ACK 请求下一块，绕开 peer_enqueue 的 256KB 清空。 */
#define LMS_T_MSG_RICH_BEGIN "MSG_RICH_BEGIN"   /* id/s/rtf_len/img_n/total */
#define LMS_T_MSG_RICH_CHUNK "MSG_RICH_CHUNK"   /* seq/seg/idx/data(base64) */
#define LMS_T_MSG_RICH_ACK   "MSG_RICH_ACK"     /* 已收下 seq，请求 seq+1 */
#define LMS_T_MSG_RICH_END   "MSG_RICH_END"
#define LMS_T_MSG_RICH_ABORT "MSG_RICH_ABORT"
#define LMS_T_CFG_SET        "CFG_SET"
#define LMS_T_GUARD_SET      "GUARD_SET"
#define LMS_T_CHECKIN_START  "CHECKIN_START"
#define LMS_T_CHECKIN_RESULT "CHECKIN_RESULT"
#define LMS_T_CHECKIN_STOP   "CHECKIN_STOP"
#define LMS_T_KICK           "KICK"
/* 批量重启整机（Windows 重启，不是重启客户端进程）。
   学生端先回 REBOOT_OS_ACK，再按 delay 错峰调用 InitiateSystemShutdownEx 重启；
   签到进行中学生端拒绝执行，回 ok=0。
   单独一个类型而不是复用 REBOOT：老客户端不认识它就不会误把"重启电脑"
   执行成"重启自己"。 */
#define LMS_T_REBOOT_OS      "REBOOT_OS"
#define LMS_T_REBOOT_OS_ACK  "REBOOT_OS_ACK"

/* 批量关机（整机断电停机，不是注销/休眠）。
   与 REBOOT_OS 同一套语义：先回 SHUTDOWN_OS_ACK，再按 delay 错峰关机；
   签到进行中学生端拒绝执行，回 ok=0。
   单独一个类型而不是给 REBOOT_OS 加参数：老客户端会忽略不认识的参数，
   把"关机"照样执行成"重启"，那是比不执行更糟的结果。 */
#define LMS_T_SHUTDOWN_OS      "SHUTDOWN_OS"
#define LMS_T_SHUTDOWN_OS_ACK  "SHUTDOWN_OS_ACK"

/* ---- 批量更新 ----
   传输走同一条控制连接，不新开端口：链路上已经有 token 鉴权和在线状态，
   复用比再写一套 HTTP 服务省事。整包不能一次推——peer 的发送队列超过
   256KB 会被清空，所以按 LMS_MAX_CHUNK 拉模式分块（见 lms_teacher.c）。 */
#define LMS_T_UPD_BEGIN      "UPD_BEGIN"   /* 包元信息：版本/架构/大小/哈希/块数 */
#define LMS_T_UPD_CHUNK      "UPD_CHUNK"   /* 一块 base64 数据 */
#define LMS_T_UPD_END        "UPD_END"
#define LMS_T_UPD_ABORT      "UPD_ABORT"   /* 教师端换包或取消 */
#define LMS_T_UPD_APPLY      "UPD_APPLY"   /* 老师点「生效」后才发，学生端不自动装 */
#define LMS_T_UPD_ACK        "UPD_ACK"     /* 学生端：这一块写完，请求下一块 */
#define LMS_T_UPD_RESULT     "UPD_RESULT"  /* 学生端：rejected/ready/applied/failed */

/* ---- 批量执行脚本 ----
   两种来源共用同一套执行帧，区别只在脚本文件怎么来：
   - 传送模式（mode=trans）：老师选文件，复用更新的拉模式分块落盘并验签，
     到 READY 后老师再点「执行脚本」，学生端回 EXEC 才跑；
   - 本地模式（mode=local）：脚本已经在学生机上（同一路径），不传文件，
     EXEC 直接带本地绝对路径，可选带期望 sha256 让学生端执行前比对。
   单独用 SCRIPT_* 类型：老客户端不认识就丢弃，不会误执行。 */
#define LMS_T_SCRIPT_BEGIN   "SCRIPT_BEGIN"  /* 传送模式：文件名/扩展名/大小/哈希/块数 */
#define LMS_T_SCRIPT_CHUNK   "SCRIPT_CHUNK"  /* 一块 base64 数据 */
#define LMS_T_SCRIPT_END     "SCRIPT_END"
#define LMS_T_SCRIPT_ABORT   "SCRIPT_ABORT"  /* 教师端换脚本/取消 */
#define LMS_T_SCRIPT_EXEC    "SCRIPT_EXEC"   /* 老师点「执行」后才发：mode/timeout/args(+本地path/sha256) */
#define LMS_T_SCRIPT_ACK     "SCRIPT_ACK"    /* 学生端：这一块写完，请求下一块 */
#define LMS_T_SCRIPT_RESULT  "SCRIPT_RESULT" /* 学生端：running/done/failed/rejected/timeout + exit/out/err/ch/sha */

/* 脚本大小上限：合法脚本通常几十 KB，32MB 纯粹防填盘。两端共用同一常量。 */
#define LMS_SCRIPT_MAX_SIZE  (32LL * 1024 * 1024)

/* 单台机器的脚本状态（教师端 peer.scr_state），与更新状态码平行编号 */
#define LMS_SCR_IDLE         0   /* 没有脚本任务 */
#define LMS_SCR_QUEUED       1   /* 已排上（传送中等就绪 / 本地模式待执行） */
#define LMS_SCR_SENDING      2   /* 传送中 */
#define LMS_SCR_READY        3   /* 已下载校验通过，等老师点「执行」 */
#define LMS_SCR_RUNNING      4   /* 执行指令已下发 */
#define LMS_SCR_DONE         5   /* 执行完成（退出码 0） */
#define LMS_SCR_FAILED       6   /* 执行失败 / 传输失败 / 超时 */
#define LMS_SCR_SKIPPED      7   /* 客户端过旧 / 未授权 */

/* 分块大小：16KB 原始数据 → base64 约 21.8KB，加上字段头仍远低于 64KB 帧限。
   再大就要拆帧，再小则每块的 RTT 占比过高。 */
#define LMS_MAX_CHUNK        (16 * 1024)

/* 单台机器的更新状态（教师端 peer.upd_state） */
#define LMS_UPD_IDLE         0   /* 没有更新任务 */
#define LMS_UPD_QUEUED       1   /* 已排上，等学生就绪 */
#define LMS_UPD_SENDING      2   /* 正在传 */
#define LMS_UPD_READY        3   /* 已下载校验通过，等老师点「生效」 */
#define LMS_UPD_APPLYING     4   /* 生效指令已下发，等它重启回来 */
#define LMS_UPD_DONE         5   /* 新版本已生效（重连后版本号对上） */
#define LMS_UPD_FAILED       6   /* 传输或校验失败 */
#define LMS_UPD_SKIPPED      7   /* 架构不符 / 已是最新 / 版本更高 / 客户端过旧 */

/* 单台机器的重启状态（教师端 peer.reboot_state）
   判成功的依据是重连后 HELLO 里的 boot（进程启动时刻）变了，
   只看"断线又上线"会把网络抖动当成重启成功。 */
#define LMS_RB_IDLE          0   /* 没有重启任务 */
#define LMS_RB_SENT          1   /* 已下发，等学生回执 */
#define LMS_RB_ACKED         2   /* 学生已确认，等它退线再回来 */
#define LMS_RB_DONE          3   /* 重连且 boot 变了，确实重启过 */
#define LMS_RB_FAILED        4   /* 没回执 / 没回来 / 学生端拒绝 */
#define LMS_RB_SKIPPED       5   /* 没有 rebootos 能力位（<1.0.8），静默跳过 */

/* 关机复用上面这套状态码，靠 peer.power_kind 区分重启/关机：
   关机后机器本来就停在关机状态、不会自己回来，所以 ack 成功即算完成
   （LMS_RB_DONE），不等"重连且 boot 变了"——那个判据对关机永远不成立。 */
#define LMS_PWR_REBOOT       0   /* 关的是重启这条路 */
#define LMS_PWR_SHUTDOWN     1   /* 关的是关机这条路 */
/* 唤醒走同一套状态机，但它没有学生端回执：魔术包发出去就结束，
   只能等机器自己连上来判成功。SENT 的含义是"已发广播"，不是"等 ACK"。 */
#define LMS_PWR_WOL          2   /* 唤醒（Wake-on-LAN） */

/* HELLO 里学生端上报网卡 MAC（"AA-BB-CC-DD-EE-FF"，15 字节）。
   刻意不加能力位：字段存在就等于支持，省掉两处同步；老教师端忽略未知字段。
   教师端拿它做两件事——发魔术包、以及 DHCP 换 IP 后仍认得回同一台机器。 */
#define LMS_MAC_STR_LEN      18

/* 签到状态（教师端 peer.checkin 与学生端导出共用） */
#define LMS_CK_NONE          0   /* 未签到 */
#define LMS_CK_DONE          1   /* 已签到 */
#define LMS_CK_ABSENT        2   /* 缺勤 */
#define LMS_CK_NOROSTER      3   /* 不在名单 */

/* 消息送达状态（教师端 per-peer 记录用） */
#define LMS_MS_NONE           0
#define LMS_MS_SENT           1   /* 已下发，等学生点确认 */
#define LMS_MS_CONFIRMED      2   /* 学生已点确认，卡片已关 */
#define LMS_MS_REVOKED        3   /* 撤回已送达（学生端卡片已关/本条从未显示） */
#define LMS_MS_REVOKE_PENDING 4   /* 撤回帧已发，等学生回执 */
#define LMS_MS_REVOKE_TIMEOUT 5   /* 撤回发了但学生没回执，可能仍在显示 */

/* 教师端一条发送记录的状态。撤回不设时限：只要记录还在就能撤。 */
#define LMS_REC_LIVE     0   /* 已下发，可撤回 */
#define LMS_REC_REVOKING 1   /* 撤回中，部分目标还没回执 */
#define LMS_REC_REVOKED  2   /* 撤回完成（含离线目标） */
#define LMS_REC_CLOSED   3   /* 全部目标已确认，撤回无意义 */

/* 能力协商：HELLO 里 cap=<逗号分隔>，缺省视为老客户端。
   只有两端都声明 msgrecall 时撤回才保证生效，否则教师端只标"未确认"。
   update 同理：没声明的学生端不参与批量更新（第一版必须手工装一次）。 */
#define LMS_CAP_RECALL       "msgrecall"
#define LMS_CAP_UPDATE       "update"
#define LMS_CAP_REBOOT_OS    "rebootos"   /* 能执行整机重启（1.0.8 起） */
#define LMS_CAP_SHUTDOWN_OS  "shutdownos" /* 能执行整机关机（1.1.0 起） */
#define LMS_CAP_RICHMSG      "richmsg"    /* 能收 MSG_RICH_*（富文本+图片） */
#define LMS_CAP_HMAC         "hmac1"      /* 支持 HELLO 挑战应答与更新包 HMAC 验签 */
#define LMS_CAP_SCRIPT       "script1"    /* 能收 SCRIPT_* 并以管理员方式执行脚本 */

/* HMAC 子密钥派生标签（两端共用同一常量，防各自写错字符串导致互验不上） */
#define LMS_AUTH_LABEL       "lms-auth-v1"  /* HELLO 挑战应答 */
#define LMS_UPD_LABEL        "lms-upd-v1"   /* 更新包整包 HMAC */
#define LMS_SCR_LABEL        "lms-script-v1" /* 脚本整包 HMAC（传送模式验签专用） */

/* 富文本消息的规格上限。超过在教师端发送前就拦下，不发出去。
   图片不进正文流：卡片宽 400，图文混排会把图挤成一条缝；独立缩略图区
   在教室投影下更可读，也避开 RichEdit 4.1 没有 EM_INSERTIMAGE 的限制。 */
#define LMS_MAX_MSG_IMG      6
#define LMS_MAX_RTF          (192 * 1024)
#define LMS_MAX_IMG_BYTES    (512 * 1024)

typedef enum {
    LMS_UI_MSG = 1,
    LMS_UI_MSG_CLEAR,
    LMS_UI_MSG_PIN,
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
    /* 教师端启动会话号。id 只在一次教师端进程内唯一，重启会从 1 重来；
       光靠 id 去重/撤回顾会把上一轮的旧卡片当成这一轮的同一条。
       老教师端不带此字段，按 0 处理（退化为只按 id 匹配）。 */
    unsigned int session;
    int  ok;
    int  need_ack;
    int  deadline_sec;
    char title[LMS_MAX_TITLE];
    char body[LMS_MAX_BODY];
    char cls[32];
    char name[32];
    char sid[32];
    char data[LMS_MAX_UI_DATA];   /* CFG_SET / GUARD_SET 原始 payload */
    /* 富文本载荷（lms_rich_payload_t*）。普通消息为 NULL。
       用 void* 而不是结构体：载荷含 6 张图片指针，塞进来这个结构体会从
       8KB 涨到 8KB+，而它每次都是 calloc 后 PostMessage 跨线程传的。 */
    void* rich;
} lms_ui_msg_t;

#endif /* LMS_PROTO_H */
