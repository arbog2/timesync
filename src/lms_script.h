#ifndef LMS_SCRIPT_H
#define LMS_SCRIPT_H

#ifdef __cplusplus
extern "C" {
#endif

/* 教师端批量执行脚本：登记当前要下发的单个脚本（内存条，非持久化）。
   与更新包登记平行——更新包按架构挂两个，脚本只有一个（内容不分架构，
   .ps1/.bat 谁都能跑）。这里只管文件本身（扩展名/大小/sha256），
   传输与执行在 lms_teacher.c 的脚本会话里。 */

#define LMS_SCR_PATH 520
#define LMS_SCR_NAME 128   /* 纯文件名（不含目录） */

typedef struct {
    char path[LMS_SCR_PATH];   /* UTF-8 绝对路径 */
    char name[LMS_SCR_NAME];   /* UTF-8 纯文件名 */
    char ext[16];              /* ".ps1" / ".bat" / ".cmd"（小写保存） */
    long long size;
    char sha256[65];
} lms_script_pkg_t;

/* 登记一个脚本（覆盖之前的）。返回 1 成功；
   0 扩展名不支持；-1 文件读不了；-2 超过大小上限。 */
int lms_script_set_file(const char* path, char* err, int errcap);

/* 当前登记的脚本，没有返回 NULL */
const lms_script_pkg_t* lms_script_pkg(void);
void lms_script_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* LMS_SCRIPT_H */
