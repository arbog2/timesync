#ifndef LMS_ZIP_H
#define LMS_ZIP_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 只读的最小 zip 读取器：够用来打开 xlsx（它就是一个 zip）。
   不支持 ZIP64、不支持加密、不支持分卷——名单文件不会用到这些。 */
typedef struct {
    unsigned char* data;
    int size;
} lms_zip_t;

bool lms_zip_open(const char* path, lms_zip_t* z, char* err, int errcap);
void lms_zip_close(lms_zip_t* z);

/* 取一个条目并解压到新缓冲区（末尾补 0）。名字用 '/' 分隔、区分大小写。
   返回长度，失败返回 -1 并在 err 里说明原因。cap 是该条目的解压上限。 */
int lms_zip_read(lms_zip_t* z, const char* name, unsigned char** out, int cap,
                 char* err, int errcap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_ZIP_H */
