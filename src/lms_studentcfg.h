#ifndef LMS_STUDENTCFG_H
#define LMS_STUDENTCFG_H

#include <windows.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 学生端「机房设置」：教师机地址 / 端口 / 密钥 / 心跳。
   保存后原子写 config.ini，并让 agent 立刻断开重连。 */
void lms_studentcfg_open(HWND main, config_t* cfg, const char* cfgPath);

#ifdef __cplusplus
}
#endif

#endif /* LMS_STUDENTCFG_H */
