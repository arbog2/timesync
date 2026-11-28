#ifndef LMS_ROSTER_H
#define LMS_ROSTER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 名单一行：班级,学号,姓名,IP,机号 */
typedef struct {
    char cls[32];
    char sid[32];
    char name[32];
    char ip[46];
    char seat[16];
} lms_roster_row_t;

/* 导出用：签到状态由教师端填 */
typedef struct {
    char cls[32];
    char sid[32];
    char name[32];
    char ip[46];
    char seat[16];
    int  state;              /* LMS_CK_* */
    char checked_at[16];
} lms_export_row_t;

/* 逐行喂入的构建器：CSV 文本和 xlsx 单元格网格都走它，
   表头识别、列映射、空行判定的规则只留一份。 */
typedef struct {
    lms_roster_row_t* rows;
    int  cap, n, bad;
    bool header, firstRow;
    bool carry_cls;          /* 班级为空时继承上一行（Excel 合并单元格的续行） */
    int  cCls, cSid, cName, cIp, cSeat;
} lms_roster_build_t;

void lms_roster_build_init(lms_roster_build_t* b, lms_roster_row_t* rows, int cap);
/* fields 是这一行的各列（UTF-8，已 trim）。少于两列按脏行计。 */
void lms_roster_build_row(lms_roster_build_t* b, char fields[][128], int fn);
/* 返回行数；0 行返回 -1 并给一句人话。 */
int  lms_roster_build_finish(lms_roster_build_t* b, char* err, int errcap);

/* 读 CSV/TXT，自动识别 UTF-8 / ANSI(GBK) 与逗号/制表符分隔。
   返回行数；-1 = 打不开或没有有效行。err 里给一句人话。 */
int  lms_roster_load(const char* path, lms_roster_row_t* rows, int cap,
                     char* err, int errcap);
/* 从剪贴板导入：Excel/WPS 选中区域 Ctrl+C 后直接解析，不落临时文件。 */
int  lms_roster_load_clipboard(lms_roster_row_t* rows, int cap,
                               char* err, int errcap);
/* 按文件头自动选解析器：PK → xlsx，D0CF11E0 → 明确拒绝（.xls/加密），
   其余按 CSV/TXT 文本处理。 */
int  lms_roster_load_any(const char* path, lms_roster_row_t* rows, int cap,
                         char* err, int errcap);
bool lms_roster_save(const char* path, const lms_roster_row_t* rows, int n);
int  lms_roster_classes(const lms_roster_row_t* rows, int n,
                        char out[][32], int cap);
int  lms_roster_count_class(const lms_roster_row_t* rows, int n, const char* cls);
/* ips 是逗号分隔的本机地址列表；IP 匹配失败时按机号/机器名兜底 */
const lms_roster_row_t* lms_roster_match(const lms_roster_row_t* rows, int n,
                                         const char* ips, const char* host);
/* 只在指定班级的名单行里匹配（机位跨班复用时用这个，避免串到别班） */
const lms_roster_row_t* lms_roster_match_in(const lms_roster_row_t* rows, int n,
                                            const char* cls,
                                            const char* ips, const char* host);
bool lms_roster_export(const char* path, const lms_export_row_t* rows, int n,
                       const char* cls, char* err, int errcap);
void lms_roster_default_path(char* out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_ROSTER_H */
