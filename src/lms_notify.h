#ifndef LMS_NOTIFY_H
#define LMS_NOTIFY_H

#include <windows.h>
#include "config.h"
#include "lms_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

void lms_ui_init(HWND main, config_t* cfg, HINSTANCE hInst);
/* 由主窗口的 WM_LMS_NOTIFY 调用；函数内部负责 free(m) */
void lms_ui_handle(lms_ui_msg_t* m);
void lms_ui_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_NOTIFY_H */
