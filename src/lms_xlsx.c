/* xlsx 名单解析：zip 容器 + SpreadsheetML。
 *
 * 只做导入名单这一件事，所以没有引 DOM，也没有做通用 XML 解析：按标签顺序
 * 扫 <row>/<c>/<v>/<t>，够用且内存占用可控。xlsx 的格式自 2007 起没变过，
 * Excel / WPS / LibreOffice 生成的都是同一套结构。
 *
 * 处理的现实问题：
 *   - 空单元格不写进 XML，必须按 r="C5" 的列号定位，不能按出现顺序；
 *   - 共享字符串一个 <si> 可能被拆成多段 <t>（字体不同），要拼起来；
 *   - 班级列常被纵向合并，只有左上角有值，按 <mergeCell> 往下填；
 *   - 学号被 Excel 当成数字，前导零和日期序列号都要按单元格格式还原。 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "lms_xlsx.h"
#include "lms_zip.h"
#include "util.h"

#define XR_MAX_ROWS   4000
#define XR_MAX_COLS   24
#define XR_CELL_MAX   128

#define XR_SST_MAX    4000
#define XR_SST_LEN    256
#define XR_FMT_MAX    64
#define XR_REL_MAX    16

/* ------------------------------------------------------------------ */
/* 极简 XML 标签扫描                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    const char* name;
    int  nameLen;
    const char* attr;
    int  attrLen;
    bool closing;
    bool selfclose;
    const char* next;
} xtag_t;

static bool tag_is(const xtag_t* t, const char* name) {
    size_t n = strlen(name);
    return (size_t)t->nameLen == n && memcmp(t->name, name, n) == 0;
}

/* 找下一个标签。注释、<?xml?>、<!DOCTYPE> 直接跳过。 */
static bool xt_next(const char** ppos, const char* end, xtag_t* t) {
    const char* p = *ppos;
    for (;;) {
        const char* lt = (const char*)memchr(p, '<', (size_t)(end - p));
        if (!lt) return false;
        const char* q = lt + 1;
        if (q >= end) return false;

        if (*q == '?') {
            const char* e = (const char*)memchr(q, '>', (size_t)(end - q));
            if (!e) return false;
            p = e + 1;
            continue;
        }
        if (q + 2 < end && q[0] == '!' && q[1] == '-' && q[2] == '-') {
            const char* e = strstr(q + 3, "-->");
            if (!e || e + 3 > end) return false;
            p = e + 3;
            continue;
        }
        if (*q == '!') {
            const char* e = (const char*)memchr(q, '>', (size_t)(end - q));
            if (!e) return false;
            p = e + 1;
            continue;
        }

        bool closing = false;
        if (*q == '/') { closing = true; q++; }
        const char* ns = q;
        while (q < end && *q != '>' && *q != ' ' && *q != '\t' &&
               *q != '\r' && *q != '\n' && *q != '/') q++;
        if (q >= end) return false;
        const char* gt = (const char*)memchr(q, '>', (size_t)(end - q));
        if (!gt) return false;

        t->name = ns;
        t->nameLen = (int)(q - ns);
        t->closing = closing;
        t->attr = q;
        t->attrLen = (int)(gt - q);
        t->next = gt + 1;

        const char* k = gt;
        while (k > q && (k[-1] == ' ' || k[-1] == '\t' || k[-1] == '\r' || k[-1] == '\n')) k--;
        t->selfclose = (k > q && k[-1] == '/');

        *ppos = t->next;
        return true;
    }
}

/* 开标签后面紧跟的文本（到下一个 '<' 为止）。 */
static void xt_text(const xtag_t* t, const char* end, const char** s, const char** e) {
    const char* p = t->next;
    const char* lt = (const char*)memchr(p, '<', (size_t)(end - p));
    *s = p;
    *e = lt ? lt : end;
}

static int utf8_put(char* out, int oi, int cap, unsigned cp) {
    if (cp < 0x80) {
        if (oi < cap - 1) out[oi++] = (char)cp;
    } else if (cp < 0x800) {
        if (oi < cap - 2) {
            out[oi++] = (char)(0xC0 | (cp >> 6));
            out[oi++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp < 0x10000) {
        if (oi < cap - 3) {
            out[oi++] = (char)(0xE0 | (cp >> 12));
            out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[oi++] = (char)(0x80 | (cp & 0x3F));
        }
    } else {
        if (oi < cap - 4) {
            out[oi++] = (char)(0xF0 | (cp >> 18));
            out[oi++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[oi++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    return oi;
}

/* 把 [s,e) 里的实体解开后追加到 out（已有 oi 个字节）。 */
static int xu(const char* s, const char* e, char* out, int oi, int cap) {
    while (s < e && oi < cap - 1) {
        if (*s == '&') {
            const char* semi = (const char*)memchr(s, ';', (size_t)(e - s));
            int adv = semi ? (int)(semi - s) + 1 : 0;
            if (adv >= 3 && adv <= 8) {
                if (adv == 5 && memcmp(s, "&amp;", 5) == 0) { out[oi++] = '&'; s += adv; continue; }
                if (adv == 4 && memcmp(s, "&lt;", 4) == 0)  { out[oi++] = '<'; s += adv; continue; }
                if (adv == 4 && memcmp(s, "&gt;", 4) == 0)  { out[oi++] = '>'; s += adv; continue; }
                if (adv == 6 && memcmp(s, "&quot;", 6) == 0){ out[oi++] = '"'; s += adv; continue; }
                if (adv == 6 && memcmp(s, "&apos;", 6) == 0){ out[oi++] = '\''; s += adv; continue; }
                if (s[1] == '#') {
                    char tmp[12];
                    int n = adv - 3;
                    if (n > 0 && n < (int)sizeof(tmp)) {
                        memcpy(tmp, s + 2, (size_t)n);
                        tmp[n] = 0;
                        unsigned cp = (tmp[0] == 'x' || tmp[0] == 'X')
                                      ? (unsigned)strtoul(tmp + 1, NULL, 16)
                                      : (unsigned)strtoul(tmp, NULL, 10);
                        oi = utf8_put(out, oi, cap, cp);
                        s += adv;
                        continue;
                    }
                }
            }
        }
        out[oi++] = *s++;
    }
    out[oi] = 0;
    return oi;
}

static bool xt_attr(const xtag_t* t, const char* name, char* out, int cap) {
    int want = (int)strlen(name);
    const char* p = t->attr;
    const char* end = t->attr + t->attrLen;
    if (out && cap > 0) out[0] = 0;

    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '/')) p++;
        if (p >= end) break;
        const char* ns = p;
        while (p < end && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        int nlen = (int)(p - ns);
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p < end && *p == '=') p++;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p >= end) break;
        char quote = 0;
        if (*p == '"' || *p == '\'') quote = *p++;
        const char* vs = p;
        while (p < end && (quote ? *p != quote : *p != ' ')) p++;
        const char* ve = p;
        if (p < end && quote) p++;
        if (nlen == want && nlen > 0 && memcmp(ns, name, (size_t)nlen) == 0) {
            xu(vs, ve, out, 0, cap);
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* 共享字符串                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    char** item;
    int n;
} sst_t;

static void sst_add(sst_t* ss, const char* s) {
    if (!ss->item || ss->n >= XR_SST_MAX) return;
    char* cp = _strdup(s ? s : "");
    if (cp) ss->item[ss->n++] = cp;
}

static void sst_parse(const char* xml, int len, sst_t* ss) {
    const char* p = xml;
    const char* end = xml + len;
    xtag_t t;
    char buf[XR_SST_LEN];
    int blen = 0;
    bool inSi = false;

    while (xt_next(&p, end, &t)) {
        if (tag_is(&t, "si")) {
            if (!t.closing && !t.selfclose) {
                inSi = true;
                blen = 0;
                buf[0] = 0;
            } else {
                /* <si/> 也得占一个位置，否则后面的索引全错位。
                   自闭合时缓存里还是上一条的内容，必须先清掉。 */
                if (t.selfclose) buf[0] = '\0';
                sst_add(ss, buf);
                inSi = false;
            }
        } else if (inSi && tag_is(&t, "rPh")) {
            /* 注音（日文假名）不要混进姓名 */
            if (!t.closing) {
                const char* e = strstr(t.next, "</rPh>");
                if (e && e < end) p = e + 5;
            }
        } else if (inSi && tag_is(&t, "t") && !t.closing) {
            const char* s;
            const char* e;
            xt_text(&t, end, &s, &e);
            blen = xu(s, e, buf, blen, sizeof(buf));
        }
    }
}

/* ------------------------------------------------------------------ */
/* 单元格格式：日期序列号、前导零                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int  numFmtId;
    bool date;
    int  zeroPad;
} xfmt_t;

typedef struct {
    xfmt_t* xf;
    int n;
} xstyles_t;

static void fmt_analyze(const char* code, xfmt_t* f) {
    bool date = false;
    int zeros = 0;
    bool onlyZero = true;

    for (const char* p = code; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') {
            p++;
            while (*p && *p != '"') p++;
            onlyZero = false;
        } else if (c == '\\') {
            if (p[1]) p++;
            onlyZero = false;
        } else if (c == '[') {
            while (*p && *p != ']') p++;
            onlyZero = false;
        } else if (c == '0') {
            zeros++;
        } else if (c == 'y' || c == 'Y' || c == 'd' || c == 'D' ||
                   c == 'h' || c == 'H' || c == 's' || c == 'S' ||
                   c == 'm' || c == 'M') {
            date = true;
            onlyZero = false;
        } else {
            onlyZero = false;
        }
    }
    f->date = date;
    f->zeroPad = onlyZero ? zeros : 0;
}

static const int k_builtin_date[] = {
    14, 15, 16, 17, 18, 19, 20, 21, 22,
    27, 28, 29, 30, 31, 32, 33, 34, 35, 36,
    45, 46, 47,
    50, 51, 52, 53, 54, 55, 56, 57, 58
};

static void styles_parse(const char* xml, int len, xstyles_t* st) {
    struct { int id; char code[64]; } custom[32];
    memset(custom, 0, sizeof(custom));
    int ncustom = 0;

    const char* p = xml;
    const char* end = xml + len;
    xtag_t t;
    bool inXfs = false;

    while (xt_next(&p, end, &t)) {
        if (tag_is(&t, "numFmt") && !t.closing && ncustom < 32) {
            char id[16] = "", code[64] = "";
            if (xt_attr(&t, "numFmtId", id, sizeof(id)) &&
                xt_attr(&t, "formatCode", code, sizeof(code))) {
                custom[ncustom].id = atoi(id);
                _snprintf(custom[ncustom].code, sizeof(custom[ncustom].code), "%s", code);
                ncustom++;
            }
        } else if (tag_is(&t, "cellXfs")) {
            inXfs = !t.closing;
        } else if (inXfs && tag_is(&t, "xf") && !t.closing && st->n < XR_FMT_MAX) {
            char id[16] = "0";
            xt_attr(&t, "numFmtId", id, sizeof(id));
            xfmt_t* f = &st->xf[st->n++];
            f->numFmtId = atoi(id);
            f->date = false;
            f->zeroPad = 0;

            const char* code = NULL;
            for (int i = 0; i < ncustom; i++) {
                if (custom[i].id == f->numFmtId) { code = custom[i].code; break; }
            }
            if (code) {
                fmt_analyze(code, f);
            } else {
                for (size_t i = 0; i < sizeof(k_builtin_date) / sizeof(k_builtin_date[0]); i++) {
                    if (k_builtin_date[i] == f->numFmtId) { f->date = true; break; }
                }
            }
        }
    }
}

/* Excel 序列号 → 日期。1899-12-30 为 0（含 1900 闰年 bug 的历史遗留约定）。 */
static void serial_to_text(double v, char* out, int cap) {
    long days = (long)floor(v);
    double frac = v - (double)days;
    if (days < 0) days = 0;

    long z = days - 25569 + 719468;   /* 转成 1970 纪元起算的"天" */
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = (long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : -9);
    if (m <= 2) y++;

    int secs = (int)(frac * 86400.0 + 0.5);
    if (secs >= 86400) secs = 86399;
    if (secs > 0) {
        _snprintf(out, cap, "%04ld-%02u-%02u %02d:%02d", y, m, d, secs / 3600, (secs / 60) % 60);
    } else {
        _snprintf(out, cap, "%04ld-%02u-%02u", y, m, d);
    }
    out[cap - 1] = '\0';
}

static void copy_str(char* dst, int cap, const char* src) {
    if (!dst || cap <= 0) return;
    if (!src) src = "";
    _snprintf(dst, (size_t)cap, "%s", src);
    dst[cap - 1] = '\0';
}

static void fmt_number(const char* raw, int styleIdx, xstyles_t* st, char* out, int cap) {
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    char* endp = NULL;
    double d = strtod(raw, &endp);
    if (!endp || *endp != '\0') {          /* 不是纯数字，原样输出 */
        copy_str(out, cap, raw);
        return;
    }

    const xfmt_t* f = NULL;
    if (st && st->xf && styleIdx >= 0 && styleIdx < st->n) f = &st->xf[styleIdx];

    if (f && f->date) {
        serial_to_text(d, out, cap);
        return;
    }
    bool integer = (d == (double)(long long)d) && d > -1e15 && d < 1e15;
    if (f && f->zeroPad > 0 && integer && d >= 0) {
        _snprintf(out, cap, "%0*lld", f->zeroPad, (long long)d);
    } else if (integer) {
        _snprintf(out, cap, "%lld", (long long)d);
    } else {
        _snprintf(out, cap, "%g", d);
    }
    out[cap - 1] = '\0';
}

/* ------------------------------------------------------------------ */
/* 工作表                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    int r1, c1, r2, c2;
} xmerge_t;

typedef struct {
    unsigned char* data;
    int  len;

    char** cells;          /* XR_MAX_ROWS * XR_MAX_COLS 个指针，稀疏存储 */
    int  maxRow;

    sst_t* sst;
    xstyles_t* st;

    xmerge_t merge[32];
    int nmerge;
} sheet_t;

static char* xr_get(char** cells, int r, int c) {
    if (!cells || r < 1 || r > XR_MAX_ROWS || c < 0 || c >= XR_MAX_COLS) return NULL;
    return cells[(size_t)(r - 1) * XR_MAX_COLS + c];
}

static void xr_put(char** cells, int r, int c, const char* v) {
    if (!cells || !v || !v[0]) return;
    if (r < 1 || r > XR_MAX_ROWS || c < 0 || c >= XR_MAX_COLS) return;
    char* cp = _strdup(v);
    if (!cp) return;
    char** slot = &cells[(size_t)(r - 1) * XR_MAX_COLS + c];
    free(*slot);
    *slot = cp;
}

static void xr_free_all(char** cells) {
    if (!cells) return;
    size_t n = (size_t)XR_MAX_ROWS * XR_MAX_COLS;
    for (size_t i = 0; i < n; i++) free(cells[i]);
    free(cells);
}

static void parse_ref(const char* ref, int* row, int* col) {
    /* 饱和累积：ref 来自不可信 xlsx，超长列字母/行号会让 c*26、r*10 溢出
       int（UB）。超过合理上限（列 100 万、行 1 亿）后停累加只吃字符，
       结果仍是"远超表范围"被上层拒绝，语义不变。 */
    long long c = 0, r = 0;
    const char* p = ref;
    while (*p >= 'A' && *p <= 'Z') {
        if (c < 1000000LL) c = c * 26 + (*p - 'A' + 1);
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        if (r < 100000000LL) r = r * 10 + (*p - '0');
        p++;
    }
    *row = (int)r;
    *col = (int)c - 1;
}

static void cell_store(sheet_t* sh, int r, int c, const char* type, int style,
                       const char* val) {
    if (r < 1 || c < 0) return;
    char out[XR_CELL_MAX];
    out[0] = '\0';

    if (type[0] == 's' && type[1] == '\0') {              /* 共享字符串索引 */
        int idx = atoi(val);
        if (sh->sst && sh->sst->item && idx >= 0 && idx < sh->sst->n)
            copy_str(out, sizeof(out), sh->sst->item[idx]);
    } else if (strcmp(type, "inlineStr") == 0 || strcmp(type, "str") == 0) {
        copy_str(out, sizeof(out), val);
    } else if (type[0] == 'b' && type[1] == '\0') {
        copy_str(out, sizeof(out), (val[0] == '1') ? "1" : "0");
    } else if (type[0] == 'e' && type[1] == '\0') {
        return;                                           /* #N/A 之类留空 */
    } else if (type[0] == 'd' && type[1] == '\0') {
        copy_str(out, sizeof(out), val);                   /* ISO 日期文本 */
    } else {
        fmt_number(val, style, sh->st, out, sizeof(out));
    }

    if (out[0]) xr_put(sh->cells, r, c, out);
}

static void sheet_parse(sheet_t* sh) {
    const char* xml = (const char*)sh->data;
    const char* end = xml + sh->len;
    const char* p = xml;
    xtag_t t;

    bool inCell = false;
    int cr = 0, cc = -1, cstyle = 0;
    char ctype[16];
    char buf[XR_CELL_MAX * 2];
    int blen = 0;

    ctype[0] = '\0';
    buf[0] = '\0';

    while (xt_next(&p, end, &t)) {
        if (tag_is(&t, "c")) {
            if (!t.closing) {
                char ref[24] = "", s[16] = "", ty[16] = "";
                xt_attr(&t, "r", ref, sizeof(ref));
                xt_attr(&t, "s", s, sizeof(s));
                xt_attr(&t, "t", ty, sizeof(ty));

                cr = 0;
                cc = -1;
                parse_ref(ref, &cr, &cc);
                cstyle = atoi(s);
                copy_str(ctype, sizeof(ctype), ty);
                blen = 0;
                buf[0] = '\0';
                inCell = true;
                if (cr > sh->maxRow && cr <= XR_MAX_ROWS) sh->maxRow = cr;
            } else if (inCell) {
                cell_store(sh, cr, cc, ctype, cstyle, buf);
                inCell = false;
            }
            continue;
        }

        if (!inCell) {
            if (tag_is(&t, "mergeCell") && !t.closing && sh->nmerge < 32) {
                char ref[40] = "";
                if (xt_attr(&t, "ref", ref, sizeof(ref))) {
                    char* colon = strchr(ref, ':');
                    if (colon) {
                        *colon = '\0';
                        int r1 = 0, c1 = -1, r2 = 0, c2 = -1;
                        parse_ref(ref, &r1, &c1);
                        parse_ref(colon + 1, &r2, &c2);
                        if (r1 > 0 && r2 >= r1 && c1 >= 0 && c2 >= c1) {
                            sh->merge[sh->nmerge].r1 = r1;
                            sh->merge[sh->nmerge].c1 = c1;
                            sh->merge[sh->nmerge].r2 = r2;
                            sh->merge[sh->nmerge].c2 = c2;
                            sh->nmerge++;
                        }
                    }
                }
            }
            continue;
        }

        if (tag_is(&t, "v") && !t.closing) {
            const char* s;
            const char* e;
            xt_text(&t, end, &s, &e);
            blen = xu(s, e, buf, 0, sizeof(buf));
        } else if (tag_is(&t, "t") && !t.closing) {
            const char* s;
            const char* e;
            xt_text(&t, end, &s, &e);
            blen = xu(s, e, buf, blen, sizeof(buf));
        }
    }
}

/* 纵向合并的班级列：把左上角的值填满整块，比让老师手工补全靠谱。 */
static void sheet_apply_merges(sheet_t* sh) {
    for (int i = 0; i < sh->nmerge; i++) {
        int r1 = sh->merge[i].r1, c1 = sh->merge[i].c1;
        int r2 = sh->merge[i].r2, c2 = sh->merge[i].c2;
        if (r2 > sh->maxRow) r2 = sh->maxRow;
        if (c2 >= XR_MAX_COLS) c2 = XR_MAX_COLS - 1;
        long total = (long)(r2 - r1 + 1) * (c2 - c1 + 1);
        if (total <= 0 || total > 20000) continue;

        const char* v = xr_get(sh->cells, r1, c1);
        if (!v || !v[0]) continue;
        for (int r = r1; r <= r2; r++) {
            for (int c = c1; c <= c2; c++) {
                if (!xr_get(sh->cells, r, c)) xr_put(sh->cells, r, c, v);
            }
        }
    }
}

static void trim_sp(char* s) {
    char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
}

static int sheet_to_roster(sheet_t* sh, lms_roster_row_t* rows, int cap) {
    static char fields[XR_MAX_COLS][128];
    lms_roster_build_t b;
    lms_roster_build_init(&b, rows, cap);
    b.carry_cls = true;

    for (int r = 1; r <= sh->maxRow && r <= XR_MAX_ROWS; r++) {
        bool any = false;
        for (int c = 0; c < XR_MAX_COLS; c++) {
            const char* v = xr_get(sh->cells, r, c);
            fields[c][0] = '\0';
            if (v) {
                copy_str(fields[c], sizeof(fields[c]), v);
                trim_sp(fields[c]);
                if (fields[c][0]) any = true;
            }
        }
        if (!any) continue;
        lms_roster_build_row(&b, fields, XR_MAX_COLS);
        if (b.n >= cap) break;
    }
    return lms_roster_build_finish(&b, NULL, 0);
}

/* ------------------------------------------------------------------ */
/* 工作簿结构：sheet 名 → 文件路径                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char id[16];
    char target[256];
} xrel_t;

static int parse_rels(lms_zip_t* z, xrel_t* rel, int cap) {
    unsigned char* rx = NULL;
    int rlen = lms_zip_read(z, "xl/_rels/workbook.xml.rels", &rx, 2 * 1024 * 1024, NULL, 0);
    if (rlen <= 0) return 0;

    const char* p = (const char*)rx;
    const char* end = p + rlen;
    xtag_t t;
    int n = 0;
    while (xt_next(&p, end, &t)) {
        if (tag_is(&t, "Relationship") && !t.closing && n < cap) {
            char id[16] = "", tgt[256] = "";
            if (xt_attr(&t, "Id", id, sizeof(id)) && xt_attr(&t, "Target", tgt, sizeof(tgt))) {
                copy_str(rel[n].id, sizeof(rel[n].id), id);
                copy_str(rel[n].target, sizeof(rel[n].target), tgt);
                n++;
            }
        }
    }
    free(rx);
    return n;
}

/* 按工作簿里出现的顺序返回工作表文件路径；顺序很重要，第一个通常是名单。 */
static int sheet_targets(lms_zip_t* z, char out[][256], int cap) {
    unsigned char* wb = NULL;
    int len = lms_zip_read(z, "xl/workbook.xml", &wb, 4 * 1024 * 1024, NULL, 0);
    if (len <= 0) return 0;

    char ids[8][16];
    int nid = 0;
    const char* p = (const char*)wb;
    const char* end = p + len;
    xtag_t t;
    while (xt_next(&p, end, &t)) {
        if (tag_is(&t, "sheet") && !t.closing && nid < 8) {
            char rid[16] = "";
            if (xt_attr(&t, "r:id", rid, sizeof(rid))) {
                copy_str(ids[nid], sizeof(ids[0]), rid);
                nid++;
            }
        }
    }
    free(wb);
    if (nid == 0) return 0;

    xrel_t rel[XR_REL_MAX];
    int nrel = parse_rels(z, rel, XR_REL_MAX);

    int n = 0;
    for (int i = 0; i < nid && n < cap; i++) {
        for (int k = 0; k < nrel; k++) {
            if (strcmp(rel[k].id, ids[i]) != 0) continue;
            if (rel[k].target[0] == '/')
                _snprintf(out[n], 256, "%s", rel[k].target + 1);
            else
                _snprintf(out[n], 256, "xl/%s", rel[k].target);
            out[n][255] = '\0';
            n++;
            break;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ */

int lms_xlsx_roster(const char* path, lms_roster_row_t* rows, int cap,
                    char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0] || !rows || cap <= 0) return -1;

    lms_zip_t z;
    if (!lms_zip_open(path, &z, err, errcap)) return -1;

    char targets[8][256];
    int nt = sheet_targets(&z, targets, 8);
    if (nt <= 0) {
        copy_str(targets[0], 256, "xl/worksheets/sheet1.xml");
        nt = 1;
    }

    sst_t sst;
    memset(&sst, 0, sizeof(sst));
    sst.item = (char**)calloc(XR_SST_MAX, sizeof(char*));
    if (sst.item) {
        unsigned char* sx = NULL;
        int sl = lms_zip_read(&z, "xl/sharedStrings.xml", &sx, 8 * 1024 * 1024, NULL, 0);
        if (sl > 0) {
            sst_parse((const char*)sx, sl, &sst);
            free(sx);
        }
    }

    xstyles_t st;
    memset(&st, 0, sizeof(st));
    st.xf = (xfmt_t*)calloc(XR_FMT_MAX, sizeof(xfmt_t));
    if (st.xf) {
        unsigned char* xx = NULL;
        int xl = lms_zip_read(&z, "xl/styles.xml", &xx, 4 * 1024 * 1024, NULL, 0);
        if (xl > 0) {
            styles_parse((const char*)xx, xl, &st);
            free(xx);
        }
    }

    int result = -1;
    char lastErr[256] = "";

    /* 第一个表没数据就试下一个：很多模板第一页是封面。最多看 4 个。 */
    for (int i = 0; i < nt && i < 4; i++) {
        unsigned char* sx = NULL;
        int sl = lms_zip_read(&z, targets[i], &sx, 16 * 1024 * 1024, lastErr, sizeof(lastErr));
        if (sl <= 0) continue;

        char** cells = (char**)calloc((size_t)XR_MAX_ROWS * XR_MAX_COLS, sizeof(char*));
        if (!cells) {
            free(sx);
            break;
        }

        sheet_t sh;
        memset(&sh, 0, sizeof(sh));
        sh.data = sx;
        sh.len = sl;
        sh.cells = cells;
        sh.sst = &sst;
        sh.st = &st;

        sheet_parse(&sh);
        sheet_apply_merges(&sh);
        result = sheet_to_roster(&sh, rows, cap);

        xr_free_all(cells);
        free(sx);
        if (result > 0) break;
    }

    for (int i = 0; i < sst.n; i++) free(sst.item[i]);
    free(sst.item);
    free(st.xf);
    lms_zip_close(&z);

    if (result <= 0) {
        if (err) _snprintf(err, errcap, "%s", lastErr[0] ? lastErr :
            "xlsx 里没读到名单行。确认第一个工作表有「班级/学号/姓名/IP/机号」列");
        return -1;
    }

    LOG_INFO("xlsx: parsed %d roster rows from %s", result, path);
    return result;
}
