#ifndef LMS_TEACHRICH_H
#define LMS_TEACHRICH_H

#include <windows.h>
#include <stdbool.h>
#include "lms_rich.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 教师端「消息推送」面板的富文本编辑器：
   正文用系统自带 RichEdit（Msftedit.dll / RICHEDIT50W），格式工具条和图片条
   是它的配套控件。全部由本模块自绘，lms_teachui.c 只负责摆位置和收结果。 */

/* 加载 Msftedit.dll。返回 false 表示这台机器上没有富文本组件，
   调用方要退回纯文本模式（正文仍用普通 EDIT）。 */
bool lms_teachrich_init(void);
bool lms_teachrich_available(void);

/* 正文控件。rich_ok 为 false 时返回 NULL，调用方改用普通 EDIT。 */
HWND lms_teachrich_create_body(HWND parent, int id, int x, int y, int w, int h);
/* 图片条（自绘，显示已附加的图片缩略图，点一下删掉）。 */
HWND lms_teachrich_create_bar(HWND parent, int id, int x, int y, int w, int h);
/* 格式工具条：B/I/U/字号+/字号-/颜色/项目符号。 */
void lms_teachrich_create_toolbar(HWND parent, int x, int y, int h);

/* 导出正文 RTF（ASCII，含 \uN? 转义，不依赖系统代码页）。
   成功返回 0，rtf 由调用方 free；失败返回负值并在 err 里写明原因。 */
int lms_teachrich_export(HWND rich, char** rtf, int* len, char* err, int errcap);

/* 已附加的图片。count 为 0 表示没有图片。 */
int  lms_teachrich_img_count(void);
int  lms_teachrich_img_get(int idx, lms_img_t* out);   /* 深拷贝，调用方 free */

/* 图片条当前需要多高（没有图片时为 0）。 */
int  lms_teachrich_bar_height(void);

/* 图片条内容变化（粘贴/拖入/点击删除/清空）时回调。
   界面必须靠它重排一次：图片条高度是算出来的，从 0 变成 N 行时
   没人重排，条就一直是 0 高，表现为"粘贴图片没反应"。 */
void lms_teachrich_set_change_cb(void (*fn)(void));

/* 工具条按钮被点了：按控件 ID 施加格式。 */
void lms_teachrich_on_command(HWND rich, int id);

/* 接管正文的粘贴与拖放（图片走图片条）。 */
void lms_teachrich_attach(HWND rich);

/* 导入一张图片（剪贴板或文件），内部深拷贝。返回 0 成功。 */
int  lms_teachrich_import_clipboard(char* err, int errcap);
int  lms_teachrich_import_file(const char* path, char* err, int errcap);

/* 清空正文与图片。现行实现发送成功后**不**调用它（老师常连发相近内容），
   只在面板销毁时由模块内部清理；保留导出接口以备"发送后清空"的开关。 */
void lms_teachrich_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_TEACHRICH_H */
