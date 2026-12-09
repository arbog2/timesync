#ifndef UTIL_H
#define UTIL_H

/* windows.h first so timeval/winsock conflicts don't arise; windows.h
   defines its own, winsock2 must be included before windows.h if used.
   config.h -> windows.h is fine. */
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

/* C++ 文件（lms_img.cpp）也要用这些函数。不加 extern "C" 的话 C++ 编译器会
   给符号加修饰，链接时找不到 C 编译出来的实现。 */
#ifdef __cplusplus
extern "C" {
#endif

/* ---------- logging ---------- */
#define LOG_LEVEL_DEBUG 0
#define LOG_LEVEL_INFO  1
#define LOG_LEVEL_WARN  2
#define LOG_LEVEL_ERROR 3

void util_log_init(const char* logFile, int minLevel);
void util_log_set_min_level(int level);
void util_logf(int level, const char* fmt, ...);

#define LOG_DEBUG(...) util_logf(LOG_LEVEL_DEBUG, __VA_ARGS__)
#define LOG_INFO(...)  util_logf(LOG_LEVEL_INFO,  __VA_ARGS__)
#define LOG_WARN(...)  util_logf(LOG_LEVEL_WARN,  __VA_ARGS__)
#define LOG_ERROR(...) util_logf(LOG_LEVEL_ERROR, __VA_ARGS__)

/* single instance lock via named mutex; returns NULL if acquired else existing handle */
HANDLE util_single_instance(const char* name);

/* ---------- shared state lock ----------
   进程内多处"UI 线程写、worker 线程读"的共享状态（config 整块、task_state
   的 last_error 等）都串在这一把锁上。锁内只做内存拷贝、不做 IO、不起线程，
   因此各线程持锁时间都是微秒级。
   这些字段此前由各调用方自行同步（有的完全没有），导致整结构体赋值与逐字段
   读取并发、UTF-8 序列被从中间改写等数据竞争。统一收敛到此处。 */
void util_state_lock(void);
void util_state_unlock(void);

/* ---------- program directory ----------
   %ProgramData%\LANTimeSync 下放着 config.ini、日志与 auth.dat。
   该目录若由 SYSTEM（服务）或开机 /RL HIGHEST 任务先创建，属主是 SYSTEM，
   之后登录的标准用户既写不了日志也存不了配置，而且失败是静默的——
   没有任何弹窗、日志里也只剩"打不开"的间接痕迹。
   这里在进程启动时统一建目录并把 ACL 放开到 BUILTIN\Users，
   让同一台机器上的任何账户都能写（本程序的形态是单机单 LOG，无多租户隔离需求）。
   非致命：设 ACL 失败只记 debug，不影响后续逻辑。 */
void util_ensure_program_dir(void);

/* ---------- logging ---------- */
/* 日志是否真的可写。log_enabled=true 但文件打不开时（权限/磁盘/路径）为 false。
   GUI 用它在"查看日志"处把静默失败变成一句可见的提示。 */
bool util_log_active(void);

/* ---------- privilege / architecture probes ----------
   这些探针此前在 service.c / startup.c / ntpserver.c / timeset.c 里各存一份
   几乎逐字相同的实现（4 份 is_elevated、2 份 is_wow64、2 份 System32 路径拼接）。
   统一收敛到此处，各模块只保留自己的语义包装。 */

/* 当前进程是否已提权（TokenElevation）。非提权但持有管理员凭据时返回 false。 */
bool util_is_elevated(void);

/* 32 位进程是否运行在 64 位系统上（WOW64）。用 GetProcAddress 动态取
   IsWow64Process，Win7 起可用，不产生 kernel32 的静态导入。 */
bool util_is_wow64(void);

/* GetWindowsDirectoryW，失败或被截断时回退 "C:\\Windows"。 */
void util_get_windows_dir(WCHAR* out, size_t cap);

/* 拼出 %WINDIR%\<System32|Sysnative>\<leaf> 的完整路径。
   32 位进程在 64 位系统上访问 System32 会被重定向到 SysWOW64，
   里面的 netsh.exe / schtasks.exe 是 32 位的，对 64 位 SCM 会失败，
   因此必须走 Sysnative（仅 32 位可见）。 */
void util_build_sys_bin_path(const WCHAR* leaf, WCHAR* out, size_t cap);

/* 按字符边界复制 UTF-8。strncpy/strcpy 按字节截断会把一个汉字切成半截，
   后面再转宽字符就是乱码方块。 */
void util_utf8_copy(char* dst, int cap, const char* src);

/* 自身 exe 的 FileVersion，四段点分（如 "1.0.0.0"）。读不到返回 false，out 置空。
   版本号来自 version.h → resource.rc 的 VERSIONINFO，不要另外硬编码。 */
bool util_self_build(char* out, int cap);

/* 任意 exe 的 FileVersion（UTF-8 路径）。更新包解析用。 */
bool util_file_build(const char* path, char* out, int cap);

/* 编译期进程架构："x64" / "x86" / "arm64"。
   注意这是进程架构，不是 OS 架构——32 位程序跑在 64 位系统上仍然是 "x86"。
   更新包必须按这个字段匹配，否则会把 x64 包推给 32 位机房。 */
const char* util_arch(void);

/* 文件 SHA-256，输出 64 位小写十六进制。cap 至少 65。 */
bool util_sha256_file(const char* path, char* hex, int cap);

/* 随机字节（BCryptGenRandom）。挑战应答的 nonce 用它，失败返回 false。 */
bool util_random_bytes(unsigned char* out, int n);

/* HMAC-SHA256（key 为任意长度字节）。out32 输出 32 字节摘要。 */
bool util_hmac_sha256(const unsigned char* key, int keylen,
                      const unsigned char* data, int len,
                      unsigned char out32[32]);

/* 文件流式 HMAC-SHA256，输出 64 位小写十六进制。cap 至少 65。
   更新包整包认证用：与 util_sha256_file 同一遍历方式，分块读不占内存。 */
bool util_hmac_sha256_file(const char* path,
                           const unsigned char* key, int keylen,
                           char* hex, int cap);

/* 四段版本比较：a>b 返回 1，相等 0，a<b 返回 -1。
   必须按整数逐段比，字符串比较会让 "1.10" 小于 "1.9"。 */
int util_vercmp(const char* a, const char* b);

/* windows FILETIME helpers */
uint64_t util_filetime_to_unix_ms(const FILETIME* ft);
void     util_unix_ms_to_filetime(uint64_t ms, FILETIME* ft);

#ifdef __cplusplus
}
#endif

#endif /* UTIL_H */
