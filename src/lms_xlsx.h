#ifndef LMS_XLSX_H
#define LMS_XLSX_H

#include "lms_roster.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 读 .xlsx 第一个有数据的工作表，填进名单行。返回行数，-1 失败。
   不依赖 Excel/WPS/任何第三方库：自带 zip + inflate + 极简 XML 扫描。 */
int lms_xlsx_roster(const char* path, lms_roster_row_t* rows, int cap,
                    char* err, int errcap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_XLSX_H */
