#ifndef LMS_IMG_H
#define LMS_IMG_H

#include <windows.h>
#include <stdbool.h>
#include "lms_rich.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 图片处理：剪贴板取图、缩放、PNG 编解码、缩略图绘制。
   走 GDI+ flat API（系统自带，Win7+ 全有），不引第三方库。 */

bool lms_img_init(void);       /* GdiplusStartup，可重复调用 */
void lms_img_shutdown(void);

/* 从剪贴板导入。优先 CF_HDROP（资源管理器复制的图片文件），
   其次 CF_DIB / CF_BITMAP（截图工具）。成功返回 0，out 里的 png 由调用方 free。
   返回 -1 剪贴板没有图；-2 解码失败；-3 图片过大；-4 内存不足。 */
int lms_img_from_clipboard(lms_img_t* out, char* err, int errcap);

/* 从文件导入，按扩展名过滤，统一重编码成 PNG（顺带剥掉 EXIF 和畸形数据）。 */
int lms_img_from_file(const char* utf8_path, lms_img_t* out, char* err, int errcap);

/* 从 HBITMAP 导入（缩放 + PNG 编码）。gif 等动图只取首帧。 */
int lms_img_from_hbitmap(HBITMAP hbm, lms_img_t* out);

/* 把 PNG 画进目标矩形，等比缩放居中，背景留白。 */
void lms_img_draw_thumb(HDC dc, const lms_img_t* img, RECT rc);

/* 取图片像素尺寸：img->w/h 有效就直接用，否则解码 PNG 再取。
   预览窗要靠它定窗口大小。成功返回 true。 */
bool lms_img_size(const lms_img_t* img, int* w, int* h);

/* 按最长边 max_side 等比缩小。internal。 */
void lms_img_free(lms_img_t* img);

#ifdef __cplusplus
}
#endif

#endif /* LMS_IMG_H */
