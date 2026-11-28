#ifndef LMS_TEACHUI_H
#define LMS_TEACHUI_H

#include <windows.h>
#include "config.h"
#include "task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 打开（或聚焦）教师端「机房管理」窗口。
   standalone=true 表示跑在独立的 teacher.exe 里：关窗即退出、本机设置不显示角色。 */
bool lms_teachui_open(config_t* cfg, const char* cfgPath, task_state_t* state);
void lms_teachui_set_standalone(bool on);

#ifdef __cplusplus
}
#endif

#endif /* LMS_TEACHUI_H */
