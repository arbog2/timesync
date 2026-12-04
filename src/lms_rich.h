#ifndef LMS_RICH_H
#define LMS_RICH_H

#include <windows.h>
#include <stdbool.h>
#include "lms_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 富文本消息的载荷：RTF 正文 + 最多 6 张独立图片（PNG）。
   教师端和学生端共用，谁分配谁释放。 */
typedef struct {
    unsigned char* png;
    int            len;
    int            w, h;
} lms_img_t;

typedef struct {
    char*      rtf;        /* ASCII RTF，不含结尾 0 */
    int        rtf_len;
    int        img_n;
    lms_img_t  img[LMS_MAX_MSG_IMG];
} lms_rich_payload_t;

lms_rich_payload_t* lms_rich_alloc(void);
void lms_rich_free(lms_rich_payload_t* p);

/* RTF 危险组剥离：OLE 对象、内嵌图片、字段、主题数据等整组丢掉。
   教师端发送前和学生端加载前各做一次——前者防误粘 OLE 对象，
   后者防被篡改的帧把学生端 RichEdit 当宿主。返回输出长度，-1 失败。 */
int lms_rich_sanitize(const char* in, int in_len, char** out, int* out_len);

/* RTF → 纯文本（UTF-8），给不认识 richmsg 的老客户端降级用。
   按 UTF-8 字符边界截断到 cap 以内。 */
void lms_rich_to_plain(const char* rtf, int len, char* out, int cap);

/* 轻量校验和：TCP 本身可靠，这里只防"发送端算错长度导致学生端组出半截内容"。
   不引 SHA-256 是为了少一份 BCrypt 调用和 32 字节字段。 */
unsigned lms_rich_crc(const void* p, int n);

#ifdef __cplusplus
}
#endif

#endif /* LMS_RICH_H */
