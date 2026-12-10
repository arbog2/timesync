#ifndef LMS_SCRRUN_H
#define LMS_SCRRUN_H

#include <windows.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 批量执行脚本：学生端执行引擎（学生/教师两个 exe 都链接本模块：
   教师端只用路径校验，学生端用执行与请求文件通道）。

   管理员执行两级通道：
   - 服务通道：托盘 agent 把请求文件写到 ProgramData\LANTimeSync\script\，
     以 SYSTEM 运行的服务轮询认领、执行、写结果文件；
   - runas 回退：服务未装时 agent 用 ShellExecuteEx(runas) 拉自身
     --script-exec 隐藏模式执行同一个请求文件。
   服务是 Session 0，脚本里拉起的 GUI 子进程不可见——面向无界面的
   管理脚本（注册表/服务/文件类）没问题。 */

/* 路径扩展名白名单（大小写不敏感）：.ps1 / .bat / .cmd */
bool lms_scr_path_is_script(const WCHAR* path);

/* 本地模式路径校验（UTF-8）：必须是盘符绝对路径（X:\ 或 X:/），
   不许 UNC、不许 % 环境变量展开、不许引号与换行，扩展名必须在白名单内。
   ok 时返回 true，err 里是给老师看的原因（可空）。 */
bool lms_scr_local_path_ok(const char* path, char* err, int errcap);

/* 一次执行的结果。out/err 是单行化后的截断文本（换行已转义为字面 \n）。 */
typedef struct {
    char state[16];        /* running/done/failed/rejected/timeout（结果文件里用） */
    char ch[16];           /* 实际通道：service/runas/direct */
    int  exit_code;
    DWORD dur_ms;
    bool timed_out;
    char out[2048];
    char err[2048];
    char reason[128];
    char sha256[65];       /* 实际执行文件的 sha256（本地模式审计用） */
} lms_scr_run_t;

/* 真执行：按扩展名选解释器（ps1 → powershell -File；bat/cmd → cmd /c），
   管道捕获输出、Job Object 超时整树强杀。调用者须已提权或 SYSTEM，
   本函数不做任何验签（验签在 exec_request 里先做）。 */
bool lms_scrun_run_file(const WCHAR* script_path, const char* args_utf8,
                        int timeout_sec, lms_scr_run_t* out);

/* 请求文件（agent → 服务/提权子进程的交接单，逐行 key=value，UTF-8）： */
typedef struct {
    unsigned id;
    char path[1024];       /* 脚本绝对路径（UTF-8） */
    char sha256[65];       /* 期望 sha256，空=不比对（仅本地模式可空） */
    char hmac[65];         /* 期望整包 HMAC，空=不验签（仅本地模式） */
    char label[32];        /* HMAC 派生标签（传送模式为 LMS_SCR_LABEL） */
    char mode[16];         /* trans / local */
    int  timeout_sec;
    char args[256];
} lms_scr_req_t;

bool lms_scrun_write_request(const char* req_path,
                             const lms_scr_req_t* req);
bool lms_scrun_read_request(const char* req_path, lms_scr_req_t* req);

/* req-xxx.txt → res-xxx.txt（同目录）；推导失败回 false。 */
bool lms_scrun_result_path_for(const char* req_path, char* out, int cap);

/* 读结果文件并解析到 out（部分字段缺失按缺省填）。 */
bool lms_scrun_read_result(const char* res_path, lms_scr_run_t* out);

/* 通道侧入口：读请求 → 路径/大小/扩展名校验 → sha256 比对（期望非空时）
   → HMAC 验签（期望非空时，需要 token）→ 执行 → 结果落到 res 文件。
   channel 写入结果（service/runas/direct），供教师端回执展示。
   返回 false 表示连启动都没成功（结果文件里 state=rejected/failed 说明原因）。 */
bool lms_scrun_exec_request(const char* req_path, const char* token,
                            const char* channel, lms_scr_run_t* out);

/* 服务轮询线程：每 500ms 扫 script 目录认领 req-*.txt（改名 .run 防重复认领），
   逐个 exec_request 并删除 .run 文件。stop 后退出循环。 */
bool lms_scrun_service_start(const char* token);
void lms_scrun_service_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_SCRRUN_H */
