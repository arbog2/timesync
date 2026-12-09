#ifndef LMS_UPDATE_H
#define LMS_UPDATE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 教师端：更新包的登记与按架构选择。
   一个机房可能同时有 x64 和 x86 的学生机，所以按架构各挂一个包；
   下发时按目标机 HELLO 上报的 arch 自动挑，挑不到就标"架构不符"跳过。

   这里只管包本身（版本、架构、大小、哈希），不含传输。 */

#define LMS_PKG_SLOTS 2                       /* 最多两个：x64 / x86 */
#define LMS_PKG_PATH  520                     /* UTF-8 路径，中文路径按 3 字节算 */

typedef struct {
    char      path[LMS_PKG_PATH];             /* UTF-8 绝对路径 */
    char      build[32];                      /* "1.0.0.0" */
    char      arch[8];                        /* "x64" / "x86" / "arm64" */
    long long size;
    char      sha256[65];
    char      hmac[65];      /* 整包 HMAC-SHA256（共享密钥派生），随 UPD_BEGIN 下发，学生端验签后才装 */
} lms_pkg_t;

/* 登记一个包。同一架构只保留一个，后选的覆盖前一个。
   返回 1 成功；0 不是合法的学生端安装包；-1 文件读不了；
   -2 架构不受支持；-3 已经有两个不同架构的包了。 */
int lms_update_set_pkg(const char* path, char* err, int errcap);

/* 按目标架构取包，没有则返回 NULL。 */
const lms_pkg_t* lms_update_pkg_for(const char* arch);

int              lms_update_pkg_count(void);
const lms_pkg_t* lms_update_pkg_at(int i);
void             lms_update_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_UPDATE_H */
