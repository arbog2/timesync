#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_roster.h"
#include "lms_proto.h"
#include "lms_xlsx.h"
#include "util.h"

#define ROSTER_FILE_MAX  (512 * 1024)

/* 文件路径在本模块里是 ANSI（调用方用 w2a_ansi 转出来给 fopen 用），
   但 err 一路按 UTF-8 显示。拼消息前必须转一道，否则中文路径变乱码。 */
static void ansi_to_utf8(const char* in, char* out, int cap) {
    out[0] = '\0';
    if (!in || !in[0] || cap <= 0) return;
    WCHAR w[MAX_PATH * 2];
    if (MultiByteToWideChar(CP_ACP, 0, in, -1, w, MAX_PATH * 2) <= 0) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

static bool utf8_valid(const unsigned char* p, int n) {
    int i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) { i++; continue; }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + extra >= n) return false;
        for (int k = 1; k <= extra; k++) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

/* 读成 UTF-8。Excel 另存的 CSV 在中文 Windows 上默认是 GBK，
   直接按 UTF-8 用会得到乱码姓名，签到表就成了笑话。 */
static bool read_text_utf8(const char* path, char* out, int cap) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n <= 0 || n > ROSTER_FILE_MAX) { fclose(f); return false; }
    rewind(f);
    unsigned char* buf = (unsigned char*)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return false; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = 0;

    unsigned char* p = buf;
    int len = (int)rd;
    if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3;
        len -= 3;
    }

    bool ok = false;
    if (utf8_valid(p, len)) {
        if (len >= cap) {
            len = cap - 1;
            /* 按字节硬切会切断多字节序列，留下的半个字符后面 u2w 解不出来，
               名单尾巴显示成空白或方块。回退到字符边界：p[len] 是被丢弃的
               第一个字节，只要是 continuation（10xxxxxx）就说明切在字符中间，
               把这个字符整体丢掉。 */
            while (len > 0 && ((unsigned char)p[len] & 0xC0) == 0x80) len--;
        }
        memcpy(out, p, (size_t)len);
        out[len] = '\0';
        ok = true;
    } else {
        int wlen = MultiByteToWideChar(CP_ACP, 0, (const char*)p, len, NULL, 0);
        if (wlen > 0) {
            WCHAR* w = (WCHAR*)malloc(((size_t)wlen + 1) * sizeof(WCHAR));
            if (w) {
                MultiByteToWideChar(CP_ACP, 0, (const char*)p, len, w, wlen);
                w[wlen] = 0;
                int u = WideCharToMultiByte(CP_UTF8, 0, w, wlen, NULL, 0, NULL, NULL);
                if (u > 0 && u < cap) {
                    WideCharToMultiByte(CP_UTF8, 0, w, wlen, out, u, NULL, NULL);
                    out[u] = '\0';
                    ok = true;
                }
                free(w);
            }
        }
    }
    free(buf);
    return ok;
}

static void trim(char* s) {
    char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
}

/* 极简 CSV：支持 "..." 包裹与 "" 转义，逗号或制表符分隔 */
static int split_line(const char* line, char fields[][128], int max, char delim) {
    int n = 0;
    const char* p = line;
    while (n < max) {
        char* o = fields[n];
        int oi = 0;
        if (*p == '"') {
            p++;
            while (*p) {
                if (*p == '"' && p[1] == '"') { if (oi < 127) o[oi++] = '"'; p += 2; }
                else if (*p == '"') { p++; break; }
                else { if (oi < 127) o[oi++] = *p; p++; }
            }
            while (*p && *p != delim) p++;
        } else {
            while (*p && *p != delim) {
                if (oi < 127) o[oi++] = *p;
                p++;
            }
        }
        o[oi] = '\0';
        trim(o);
        n++;
        if (*p == delim) { p++; continue; }
        break;
    }
    return n;
}

static bool contains(const char* s, const char* sub) {
    return strstr(s, sub) != NULL;
}

void lms_roster_default_path(char* out, int cap) {
    out[0] = '\0';
    char prog[MAX_PATH] = "";
    if (!GetEnvironmentVariableA("ProgramData", prog, sizeof(prog))) return;
    _snprintf(out, cap, "%s\\LANTimeSync\\roster.csv", prog);
    out[cap - 1] = '\0';
}

/* ---- 逐行构建 ---- */

void lms_roster_build_init(lms_roster_build_t* b, lms_roster_row_t* rows, int cap) {
    memset(b, 0, sizeof(*b));
    b->rows = rows;
    b->cap = cap;
    b->firstRow = true;
    b->cCls = 0; b->cSid = 1; b->cName = 2; b->cIp = 3; b->cSeat = 4;
}

void lms_roster_build_row(lms_roster_build_t* b, char fields[][128], int fn) {
    if (!b || !b->rows) return;
    if (fn < 2) { b->bad++; b->firstRow = false; return; }
    if (b->n >= b->cap) return;

    bool isHeader = false;
    if (!b->header && b->firstRow) {
        for (int i = 0; i < fn; i++) {
            const char* f = fields[i];
            if (contains(f, "班级") || contains(f, "学号") || contains(f, "姓名") ||
                _stricmp(f, "class") == 0 || _stricmp(f, "name") == 0) {
                isHeader = true;
                break;
            }
        }
    }

    if (isHeader) {
        b->header = true;
        for (int i = 0; i < fn; i++) {
            const char* f = fields[i];
            if (contains(f, "班级") || _stricmp(f, "class") == 0) b->cCls = i;
            else if (contains(f, "学号") || _stricmp(f, "id") == 0 ||
                     _stricmp(f, "sid") == 0) b->cSid = i;
            else if (contains(f, "姓名") || _stricmp(f, "name") == 0) b->cName = i;
            else if (_stricmp(f, "ip") == 0 || contains(f, "地址")) b->cIp = i;
            else if (contains(f, "机号") || contains(f, "机位") ||
                     contains(f, "seat") || contains(f, "机器名")) b->cSeat = i;
        }
    } else {
        lms_roster_row_t* r = &b->rows[b->n];
        memset(r, 0, sizeof(*r));
        if (b->cCls < fn)  util_utf8_copy(r->cls,  sizeof(r->cls),  fields[b->cCls]);
        if (b->cSid < fn)  util_utf8_copy(r->sid,  sizeof(r->sid),  fields[b->cSid]);
        if (b->cName < fn) util_utf8_copy(r->name, sizeof(r->name), fields[b->cName]);
        if (b->cIp < fn)   util_utf8_copy(r->ip,   sizeof(r->ip),   fields[b->cIp]);
        if (b->cSeat < fn) util_utf8_copy(r->seat, sizeof(r->seat), fields[b->cSeat]);

        if (r->name[0] || r->sid[0] || r->ip[0]) {
            if (!r->cls[0]) {
                if (b->carry_cls && b->n > 0)
                    strncpy(r->cls, b->rows[b->n - 1].cls, sizeof(r->cls) - 1);
                else
                    strcpy(r->cls, "未分班");
            }
            b->n++;
        } else {
            b->bad++;
        }
    }
    b->firstRow = false;
}

int lms_roster_build_finish(lms_roster_build_t* b, char* err, int errcap) {
    if (!b) return -1;
    if (b->n == 0) {
        if (err) _snprintf(err, errcap,
            "没有解析到有效行。格式：班级,学号,姓名,IP,机号（第一行可为表头）");
        return -1;
    }
    return b->n;
}

/* 一段文本按行解析成名单。CSV 文件和「从 Excel 复制」的剪贴板内容走同一条
   路径：Excel 选区 Ctrl+C 放进剪贴板的正是制表符分隔、CRLF 结尾的纯文本。
   注意：单元格里带换行时 Excel 会用 "..." 把整格包起来，这里按行切会把
   它拆断；名单场景不会出现这种格子，不为它增加解析复杂度。 */
static int parse_text_rows(char* text, const char* srcName,
                           lms_roster_row_t* rows, int cap,
                           char* err, int errcap, bool carry_cls) {
    lms_roster_build_t b;
    lms_roster_build_init(&b, rows, cap);
    b.carry_cls = carry_cls;

    char* line = text;
    while (line && *line) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = '\0';

        /* 判断空行/注释时看跳过前导空白后的字符，但真正切分必须用原始行：
           Excel 复制合并单元格区域时，续行的首列是空的（行首就是 \t），
           先 trim 会把制表符吃掉，整行左移一列。 */
        char* probe = line;
        while (*probe == ' ' || *probe == '\t' || *probe == '\r') probe++;
        if (*probe && *probe != '#') {
            char fields[16][128];
            char delim = ',';
            /* 表头/数据都可能用制表符：以逗号数与制表符数决定 */
            int commas = 0, tabs = 0;
            for (const char* q = line; *q; q++) {
                if (*q == ',') commas++;
                if (*q == '\t') tabs++;
            }
            if (tabs > commas) delim = '\t';

            int fn = split_line(line, fields, 16, delim);
            if (fn >= 2) lms_roster_build_row(&b, fields, fn);
            else b.bad++;
        }
        if (!nl) break;
        line = nl + 1;
    }

    int n = lms_roster_build_finish(&b, err, errcap);
    if (n > 0 && b.bad > 0)
        LOG_WARN("roster: %d malformed line(s) skipped (%s)", b.bad, srcName);
    return n;
}

int lms_roster_load(const char* path, lms_roster_row_t* rows, int cap,
                    char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0] || !rows || cap <= 0) return -1;

    static char text[ROSTER_FILE_MAX + 16];
    if (!read_text_utf8(path, text, sizeof(text))) {
        if (err) _snprintf(err, errcap, "无法读取文件（不存在、为空或超过 512KB）");
        return -1;
    }
    return parse_text_rows(text, path, rows, cap, err, errcap, false);
}

int lms_roster_load_any(const char* path, lms_roster_row_t* rows, int cap,
                        char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0] || !rows || cap <= 0) return -1;

    unsigned char sig[4] = { 0, 0, 0, 0 };
    FILE* f = fopen(path, "rb");
    if (!f) {
        /* path 是 ANSI，err 按 UTF-8 显示：先转再拼，否则路径段乱码 */
        if (err) {
            char u8[MAX_PATH * 2] = "";
            ansi_to_utf8(path, u8, sizeof(u8));
            _snprintf(err, errcap, "打不开文件：%s", u8);
        }
        return -1;
    }
    size_t rd = fread(sig, 1, 4, f);
    fclose(f);
    if (rd == 0) {
        if (err) _snprintf(err, errcap, "文件是空的");
        return -1;
    }

    if (sig[0] == 'P' && sig[1] == 'K' && sig[2] == 3 && sig[3] == 4)
        return lms_xlsx_roster(path, rows, cap, err, errcap);

    /* D0 CF 11 E0 是 OLE 复合文档：老 .xls，或者加了密码的 .xlsx。
       两者都解不了，直接告诉老师怎么办，别让他对着"解析失败"猜。 */
    if (sig[0] == 0xD0 && sig[1] == 0xCF && sig[2] == 0x11 && sig[3] == 0xE0) {
        if (err) _snprintf(err, errcap,
            "这是 .xls 老格式或加了密码的 Excel 文件。请用 Excel/WPS 打开后"
            "「另存为 .xlsx」（不设密码）再导入。");
        return -1;
    }

    return lms_roster_load(path, rows, cap, err, errcap);
}

/* 取剪贴板纯文本。Excel 复制出来的 CF_UNICODETEXT 就是 TSV；
   WPS、记事本一样。剪贴板可能被别的进程短暂占用，重试几次。 */
static bool clipboard_text_utf8(char* out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = '\0';

    bool opened = false;
    for (int i = 0; i < 5 && !opened; i++) {
        if (OpenClipboard(NULL)) opened = true;
        else Sleep(20);
    }
    if (!opened) return false;

    bool ok = false;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const WCHAR* w = (const WCHAR*)GlobalLock(h);
        if (w) {
            int wl = (int)wcslen(w);
            int need = WideCharToMultiByte(CP_UTF8, 0, w, wl, NULL, 0, NULL, NULL);
            if (need > 0 && need < cap) {
                WideCharToMultiByte(CP_UTF8, 0, w, wl, out, cap - 1, NULL, NULL);
                out[need] = '\0';
                ok = true;
            }
            GlobalUnlock(h);
        }
    }
    if (!ok) {
        /* 老程序只放 ANSI：按当前代码页转一道，中文才不会变问号 */
        HANDLE h2 = GetClipboardData(CF_TEXT);
        if (h2) {
            const char* a = (const char*)GlobalLock(h2);
            if (a) {
                int al = (int)strlen(a);
                int need = MultiByteToWideChar(CP_ACP, 0, a, al, NULL, 0);
                if (need > 0) {
                    WCHAR* w = (WCHAR*)malloc(((size_t)need + 1) * sizeof(WCHAR));
                    if (w) {
                        MultiByteToWideChar(CP_ACP, 0, a, al, w, need);
                        int u = WideCharToMultiByte(CP_UTF8, 0, w, need, out, cap - 1, NULL, NULL);
                        if (u > 0) { out[u] = '\0'; ok = true; }
                        free(w);
                    }
                }
                GlobalUnlock(h2);
            }
        }
    }
    CloseClipboard();
    return ok;
}

int lms_roster_load_clipboard(lms_roster_row_t* rows, int cap,
                              char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!rows || cap <= 0) return -1;

    char* text = (char*)malloc(ROSTER_FILE_MAX + 16);
    if (!text) {
        if (err) _snprintf(err, errcap, "内存不足");
        return -1;
    }
    if (!clipboard_text_utf8(text, ROSTER_FILE_MAX + 16)) {
        free(text);
        if (err) _snprintf(err, errcap,
            "剪贴板里没有文本。先在 Excel 里选中区域（最好带表头）按 Ctrl+C。");
        return -1;
    }
    /* 粘贴丢了合并信息：Excel 合并区域的续行首列是空的，按上一行班级继承 */
    int n = parse_text_rows(text, "(clipboard)", rows, cap, err, errcap, true);
    free(text);
    return n;
}

bool lms_roster_save(const char* path, const lms_roster_row_t* rows, int n) {
    if (!path || !path[0] || !rows || n < 0) return false;

    char tmp[MAX_PATH + 16];
    _snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    tmp[sizeof(tmp) - 1] = '\0';

    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    fwrite("\xEF\xBB\xBF", 1, 3, f);   /* Excel 打开 UTF-8 CSV 不乱码 */
    fprintf(f, "班级,学号,姓名,IP,机号\n");
    for (int i = 0; i < n; i++) {
        fprintf(f, "%s,%s,%s,%s,%s\n", rows[i].cls, rows[i].sid, rows[i].name,
                rows[i].ip, rows[i].seat);
    }
    fclose(f);

    if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileA(path);
    if (MoveFileA(tmp, path)) return true;
    DeleteFileA(tmp);
    return false;
}

int lms_roster_classes(const lms_roster_row_t* rows, int n, char out[][32], int cap) {
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        if (!rows[i].cls[0]) continue;
        bool found = false;
        for (int k = 0; k < cnt; k++) {
            if (strcmp(out[k], rows[i].cls) == 0) { found = true; break; }
        }
        if (!found && cnt < cap) {
            strncpy(out[cnt], rows[i].cls, 31);
            out[cnt][31] = '\0';
            cnt++;
        }
    }
    return cnt;
}

int lms_roster_count_class(const lms_roster_row_t* rows, int n, const char* cls) {
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(rows[i].cls, cls) == 0) c++;
    }
    return c;
}

/* 同一批机位在不同时段给不同班用，名单里同一个 IP 出现多次是正常的。
   指定班级时只看这个班的行：先 IP，再机号兜底；找不到就返回 NULL，
   不能回落到别班，否则又变成"切了班还显示上个班的人"。 */
const lms_roster_row_t* lms_roster_match_in(const lms_roster_row_t* rows, int n,
                                            const char* cls,
                                            const char* ips, const char* host) {
    if (!rows) return NULL;
    if (!cls || !cls[0]) return lms_roster_match(rows, n, ips, host);

    char buf[256];
    strncpy(buf, ips ? ips : "", sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char* p = buf;
    while (p && *p) {
        char* comma = strchr(p, ',');
        if (comma) *comma = '\0';
        trim(p);
        if (*p) {
            for (int i = 0; i < n; i++) {
                if (strcmp(rows[i].cls, cls) != 0) continue;
                if (rows[i].ip[0] && strcmp(rows[i].ip, p) == 0) return &rows[i];
            }
        }
        if (!comma) break;
        p = comma + 1;
    }

    if (host && host[0]) {
        for (int i = 0; i < n; i++) {
            if (strcmp(rows[i].cls, cls) != 0) continue;
            if (rows[i].seat[0] && _stricmp(rows[i].seat, host) == 0) return &rows[i];
        }
    }
    return NULL;
}

const lms_roster_row_t* lms_roster_match(const lms_roster_row_t* rows, int n,
                                         const char* ips, const char* host) {
    if (!rows) return NULL;

    /* 先按 IP 精确匹配：一台机器可能有多张网卡，逐个比 */
    char buf[256];
    strncpy(buf, ips ? ips : "", sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char* p = buf;
    while (p && *p) {
        char* comma = strchr(p, ',');
        if (comma) *comma = '\0';
        trim(p);
        if (*p) {
            for (int i = 0; i < n; i++) {
                if (rows[i].ip[0] && strcmp(rows[i].ip, p) == 0) return &rows[i];
            }
        }
        if (!comma) break;
        p = comma + 1;
    }

    /* IP 没命中再按机号/机器名兜底：DHCP 换地址时名单不至于整班失配 */
    if (host && host[0]) {
        for (int i = 0; i < n; i++) {
            if (rows[i].seat[0] && _stricmp(rows[i].seat, host) == 0) return &rows[i];
        }
    }
    return NULL;
}

/* CSV 一个字段：含逗号/引号/换行时整体加引号，引号本身写成两个 */
static void csv_field(FILE* f, const char* v) {
    const char* s = v ? v : "";
    bool quote = strchr(s, ',') || strchr(s, '"') || strchr(s, '\n') || strchr(s, '\r');
    if (quote) fputc('"', f);
    for (; *s; s++) {
        if (quote && *s == '"') fputc('"', f);
        fputc(*s, f);
    }
    if (quote) fputc('"', f);
}

bool lms_roster_export(const char* path, const lms_export_row_t* rows, int n,
                       const char* cls, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0]) return false;

    FILE* f = fopen(path, "wb");
    if (!f) {
        if (err) _snprintf(err, errcap, "无法写入文件");
        return false;
    }
    fwrite("\xEF\xBB\xBF", 1, 3, f);
    fprintf(f, "班级,学号,姓名,IP,机号,状态,签到时间\n");
    for (int i = 0; i < n; i++) {
        const char* st = "未签到";
        if (rows[i].state == LMS_CK_DONE) st = "已签到";
        else if (rows[i].state == LMS_CK_ABSENT) st = "缺勤";
        else if (rows[i].state == LMS_CK_NOROSTER) st = "不在名单";
        /* 字段里有逗号/引号/换行时必须加引号，否则 Excel 打开就串列；
           导入端（split_line）本来就支持带引号的字段，两边这才对得上。 */
        csv_field(f, rows[i].cls);  fputc(',', f);
        csv_field(f, rows[i].sid);  fputc(',', f);
        csv_field(f, rows[i].name); fputc(',', f);
        csv_field(f, rows[i].ip);   fputc(',', f);
        csv_field(f, rows[i].seat); fputc(',', f);
        fprintf(f, "%s,%s\n", st, rows[i].checked_at);
    }
    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        if (err) _snprintf(err, errcap, "写入失败（磁盘满或没有权限）");
        return false;
    }
    (void)cls;
    return true;
}
