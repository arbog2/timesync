#ifndef LMS_DB_H
#define LMS_DB_H

#include <stdbool.h>

#include "lms_roster.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 名单持久化：单文件 SQLite，默认 %ProgramData%\LANTimeSync\roster.db。
   只存名单；签到结果仍是 CSV，方便老师直接拿 Excel 打开。 */

/* 打开/建库并建表。重复调用无副作用。失败返回 false 并给一句人话。 */
bool lms_db_open(char* err, int errcap);
void lms_db_close(void);

/* 当前库文件路径（未打开时为空串）。 */
const char* lms_db_file(void);

/* 整表替换（导入名单时用）：事务内先清空再批量插入。 */
bool lms_db_roster_replace(const lms_roster_row_t* rows, int n, char* err, int errcap);

/* 按插入顺序读回，最多 cap 行。返回行数，0 = 空表，-1 = 出错。 */
int  lms_db_roster_load(lms_roster_row_t* rows, int cap, char* err, int errcap);

int  lms_db_roster_count(void);

/* 从旧版本的 roster.csv 迁移一次；成功后把 CSV 改名 .migrated。
   返回迁移行数，0 表示没有 CSV 或已迁移过。 */
int  lms_db_migrate_csv(char* err, int errcap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_DB_H */
