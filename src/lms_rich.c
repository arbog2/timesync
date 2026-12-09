#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lms_rich.h"

lms_rich_payload_t* lms_rich_alloc(void) {
    return (lms_rich_payload_t*)calloc(1, sizeof(lms_rich_payload_t));
}

void lms_rich_free(lms_rich_payload_t* p) {
    if (!p) return;
    if (p->rtf) free(p->rtf);
    for (int i = 0; i < p->img_n && i < LMS_MAX_MSG_IMG; i++)
        if (p->img[i].png) free(p->img[i].png);
    free(p);
}

unsigned lms_rich_crc(const void* p, int n) {
    static unsigned tab[256];
    static bool init;
    if (!init) {
        for (unsigned i = 0; i < 256; i++) {
            unsigned c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tab[i] = c;
        }
        init = true;
    }
    unsigned crc = 0xFFFFFFFFu;
    const unsigned char* b = (const unsigned char*)p;
    for (int i = 0; i < n; i++) crc = tab[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

/* 危险组：这些控制字开头的组会让学生端 RichEdit 去加载 OLE 对象或内嵌图片，
   等于把教师端内容当代码执行。RTF 是 RichEdit 自己生成的，正常内容里不会
   出现；一旦出现就整条拒绝，不做"剥掉可疑部分再发"——半个 RTF 更危险。

   注意别把 \info / \generator / \rsidtbl 算进来：标准 RTF 头里就有
   \info（文档元数据），Word 写的文件还带 \generator 和 \rsidtbl，
   那是无害的，被误判的话每条消息都发不出去。*/
static const char* kBad[] = {
    "object", "objdata", "objclass", "objname", "pict", "fldinst",
    "themedata", "datastore", NULL
};

int lms_rich_sanitize(const char* in, int in_len, char** out, int* out_len) {
    if (!in || in_len <= 0 || !out || !out_len) return -1;
    *out = NULL;
    *out_len = 0;

    for (const char* p = in; p < in + in_len; p++) {
        if (*p != '\\') continue;
        if (p + 1 < in + in_len && (p[1] == '\\' || p[1] == '{' || p[1] == '}' || p[1] == '\'')) {
            p++;                       /* 转义序列，跳过 */
            continue;
        }
        const char* w = p + 1;
        int n = 0;
        while (w + n < in + in_len && ((w[n] >= 'a' && w[n] <= 'z') || (w[n] >= 'A' && w[n] <= 'Z'))) n++;
        if (n == 0) continue;
        for (int k = 0; kBad[k]; k++) {
            int kl = (int)strlen(kBad[k]);
            if (n == kl && _strnicmp(w, kBad[k], kl) == 0) return -1;
        }
        p = w + n - 1;
    }

    char* o = (char*)malloc((size_t)in_len + 1);
    if (!o) return -2;
    memcpy(o, in, (size_t)in_len);
    o[in_len] = '\0';
    *out = o;
    *out_len = in_len;
    return 0;
}

/* 控制字表：只关心会输出字符的，其余一律丢弃。 */
static void wide_append(WCHAR* w, int cap, int* n, WCHAR c) {
    if (*n < cap - 1) w[(*n)++] = c;
}

/* GBK 字节攒够一段再转宽字符：RTF 的中文是 \'xx 序列，逐字节转会把
   双字节汉字拆坏。 */
static void flush_bytes(WCHAR* w, int wcap, int* wn, unsigned char* buf, int* bn) {
    if (*bn <= 0) return;
    WCHAR tmp[512];
    int got = MultiByteToWideChar(CP_ACP, 0, (const char*)buf, *bn, tmp, 512);
    for (int i = 0; i < got; i++) wide_append(w, wcap, wn, tmp[i]);
    *bn = 0;
}

void lms_rich_to_plain(const char* rtf, int len, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!rtf || len <= 0) return;

    WCHAR* w = (WCHAR*)malloc(((size_t)len + 1) * sizeof(WCHAR));
    if (!w) return;
    int wn = 0;
    unsigned char gbk[1024];
    int bn = 0;
    int skip_group = 0;      /* >0：正在跳过 { \* ... } 这类目标组 */
    int depth = 0;
    int par_pending = 0;

    for (int i = 0; i < len; i++) {
        char c = rtf[i];

        if (c == '{') { depth++; continue; }
        if (c == '}') {
            if (skip_group && depth == skip_group) skip_group = 0;
            depth--;
            continue;
        }
        if (skip_group) continue;

        if (c == '\\') {
            if (i + 1 >= len) break;
            char nx = rtf[i + 1];
            if (nx == '\\' || nx == '{' || nx == '}') {
                flush_bytes(w, cap, &wn, gbk, &bn);
                wide_append(w, cap, &wn, (WCHAR)(unsigned char)nx);
                i++;
                continue;
            }
            if (nx == '*') {                 /* 目标组，整组不要 */
                skip_group = depth;
                i++;
                continue;
            }
            if (nx == '\'') {                /* \'hh */
                if (i + 4 <= len - 1 + 1) {
                    int hi = 0, lo = 0;
                    char a = rtf[i + 2], b = rtf[i + 3];
                    hi = (a >= '0' && a <= '9') ? a - '0' : (a >= 'a' && a <= 'f') ? a - 'a' + 10
                       : (a >= 'A' && a <= 'F') ? a - 'A' + 10 : -1;
                    lo = (b >= '0' && b <= '9') ? b - '0' : (b >= 'a' && b <= 'f') ? b - 'a' + 10
                       : (b >= 'A' && b <= 'F') ? b - 'A' + 10 : -1;
                    if (hi >= 0 && lo >= 0) {
                        if (bn < (int)sizeof(gbk)) gbk[bn++] = (unsigned char)(hi * 16 + lo);
                        i += 3;
                        continue;
                    }
                }
                continue;
            }
            if (nx == 'u') {                 /* \uNNNN? */
                /* 饱和累积防溢出（digits 无上限时 v*10 是 UB）；负数码点按
                   RTF 约定取补码语义（-32512 这类是高代理项的写法），先无符号
                   化再处理代理对。 */
                int j = i + 2, neg = 0;
                long long vll = 0;
                if (j < len && rtf[j] == '-') { neg = 1; j++; }
                int digits = 0;
                while (j < len && rtf[j] >= '0' && rtf[j] <= '9') {
                    if (vll < 2000000000LL) vll = vll * 10 + (rtf[j] - '0');
                    j++;
                    digits++;
                }
                if (digits > 0) {
                    unsigned cp = neg ? (unsigned)(65536LL - vll) : (unsigned)vll;
                    flush_bytes(w, cap, &wn, gbk, &bn);
                    if (cp >= 0x10000 && cp <= 0x10FFFF) {
                        /* 代理对：生成 RTF 的编辑器写 emoji 时是 \uN? 形式 */
                        cp -= 0x10000;
                        wide_append(w, cap, &wn, (WCHAR)(0xD800 + (cp >> 10)));
                        wide_append(w, cap, &wn, (WCHAR)(0xDC00 + (cp & 0x3FF)));
                    } else {
                        wide_append(w, cap, &wn, (WCHAR)cp);
                    }
                    if (j < len && rtf[j] == '?') j++;
                    i = j - 1;
                    continue;
                }
                continue;
            }
            /* 普通控制字 */
            int j = i + 1;
            while (j < len && ((rtf[j] >= 'a' && rtf[j] <= 'z') || (rtf[j] >= 'A' && rtf[j] <= 'Z'))) j++;
            int wl = j - (i + 1);
            /* 参数 */
            int pstart = j;
            if (j < len && (rtf[j] == '-' || (rtf[j] >= '0' && rtf[j] <= '9'))) {
                j++;
                while (j < len && rtf[j] >= '0' && rtf[j] <= '9') j++;
            }
            bool is_par = (wl == 3 && _strnicmp(rtf + i + 1, "par", 3) == 0);
            bool is_line = (wl == 4 && _strnicmp(rtf + i + 1, "line", 4) == 0);
            bool is_tab = (wl == 3 && _strnicmp(rtf + i + 1, "tab", 3) == 0);
            (void)pstart;
            if (is_par || is_line) {
                flush_bytes(w, cap, &wn, gbk, &bn);
                wide_append(w, cap, &wn, L'\n');
            } else if (is_tab) {
                flush_bytes(w, cap, &wn, gbk, &bn);
                wide_append(w, cap, &wn, L'\t');
            }
            /* 控制字后面跟一个空格是分隔符 */
            if (j < len && rtf[j] == ' ') j++;
            i = j - 1;
            continue;
        }

        if (c == '\r' || c == '\n') continue;
        flush_bytes(w, cap, &wn, gbk, &bn);
        wide_append(w, cap, &wn, (WCHAR)(unsigned char)c);
    }
    flush_bytes(w, cap, &wn, gbk, &bn);
    (void)par_pending;

    w[wn] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w, wn, out, cap, NULL, NULL);
    out[cap - 1] = '\0';

    /* 截断可能停在半个汉字中间，回退到字符边界 */
    int n = (int)strlen(out);
    if (n >= cap - 1) {
        while (n > 0 && ((unsigned char)out[n - 1] & 0xC0) == 0x80) n--;
        if (n > 0) {
            unsigned char lead = (unsigned char)out[n - 1];
            int need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
            if (n - 1 + need > (int)strlen(out)) n--;
        }
        out[n] = '\0';
    }
    free(w);
}
