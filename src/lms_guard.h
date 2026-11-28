#ifndef LMS_GUARD_H
#define LMS_GUARD_H

#include <stdbool.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 进程守护：keep 列表保活、block 列表查杀。
   策略来自 config.ini 的 [guard] 段，线程每 2 秒看一次文件 mtime，
   教师端下发后无需重启即可生效。

   in_service=true 时不做"服务是否在跑"的判断（自己就是服务）；
   托盘进程会判断：服务在跑就让服务干，避免两份同时拉起同一个进程。 */
void lms_guard_start(config_t* cfg, const char* cfgPath, bool in_service);
void lms_guard_stop(void);
void lms_guard_reload(const config_t* cfg);
bool lms_guard_active(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_GUARD_H */
