#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lms_zip.h"
#include "lms_inflate.h"
#include "util.h"

/* xlsx 本身就是 zip。整个文件读进内存足够：一张名单表撑死几 MB，
   设 32MB 上限，防止误选一个巨大压缩包把教师端拖死。 */
#define ZIP_FILE_MAX (32 * 1024 * 1024)
#define ZIP_ENTRY_MAX (16 * 1024 * 1024)

static unsigned rd16(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned rd32(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) |
           ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

bool lms_zip_open(const char* path, lms_zip_t* z, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!z) return false;
    z->data = NULL;
    z->size = 0;
    if (!path || !path[0]) return false;

    /* 路径按 UTF-8 转宽后打开：窄 fopen 在中文用户名/目录路径（ACP 表达不了
       的字符）下会直接打不开，与项目“内部 UTF-8、W 边界转换”的约定一致。 */
    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0) {
        if (err) _snprintf(err, errcap, "路径无效");
        return false;
    }
    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) {
        if (err) _snprintf(err, errcap, "打不开文件");
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 22 || n > ZIP_FILE_MAX) {
        fclose(f);
        if (err) _snprintf(err, errcap, "文件为空或超过 32MB");
        return false;
    }
    rewind(f);
    unsigned char* buf = (unsigned char*)malloc((size_t)n);
    if (!buf) {
        fclose(f);
        if (err) _snprintf(err, errcap, "内存不足");
        return false;
    }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if ((long)rd != n) {
        free(buf);
        if (err) _snprintf(err, errcap, "读取文件失败");
        return false;
    }
    if (rd < 4 || buf[0] != 'P' || buf[1] != 'K' || buf[2] != 3 || buf[3] != 4) {
        free(buf);
        if (err) _snprintf(err, errcap, "不是 zip/xlsx 文件");
        return false;
    }
    z->data = buf;
    z->size = (int)n;
    return true;
}

void lms_zip_close(lms_zip_t* z) {
    if (!z) return;
    free(z->data);
    z->data = NULL;
    z->size = 0;
}

/* 中央目录结束记录：从尾部往前找，注释最多 64KB。 */
static int find_eocd(const unsigned char* d, int n) {
    int min = n - 22 - 65535;
    if (min < 0) min = 0;
    for (int i = n - 22; i >= min; i--) {
        if (rd32(d + i) == 0x06054b50u) return i;
    }
    return -1;
}

int lms_zip_read(lms_zip_t* z, const char* name, unsigned char** out, int cap,
                 char* err, int errcap) {
    if (out) *out = NULL;
    if (err && errcap) err[0] = '\0';
    if (!z || !z->data || !name || !out) return -1;
    if (cap <= 0 || cap > ZIP_ENTRY_MAX) cap = ZIP_ENTRY_MAX;

    int eocd = find_eocd(z->data, z->size);
    if (eocd < 0) {
        if (err) _snprintf(err, errcap, "zip 目录损坏");
        return -1;
    }
    unsigned count = rd16(z->data + eocd + 10);
    unsigned cdOff = rd32(z->data + eocd + 16);
    if (cdOff >= (unsigned)z->size) {
        if (err) _snprintf(err, errcap, "zip 目录偏移越界");
        return -1;
    }

    int nameLen0 = (int)strlen(name);
    const unsigned char* p = z->data + cdOff;
    const unsigned char* end = z->data + z->size;

    for (unsigned i = 0; i < count; i++) {
        if (p + 46 > end || rd32(p) != 0x02014b50u) break;
        unsigned method = rd16(p + 10);
        unsigned csize  = rd32(p + 20);
        unsigned usize  = rd32(p + 24);
        int nlen        = (int)rd16(p + 28);
        int elen        = (int)rd16(p + 30);
        int clen        = (int)rd16(p + 32);
        unsigned lho    = rd32(p + 42);
        const char* nm  = (const char*)(p + 46);

        bool match = (nlen == nameLen0) && (memcmp(nm, name, (size_t)nlen) == 0);
        if (match) {
            if (method != 0 && method != 8) {
                if (err) _snprintf(err, errcap,
                    "xlsx 里用了不支持的压缩方式（%u），请用 Excel/WPS 重新另存", method);
                return -1;
            }
            if (lho + 30 > (unsigned)z->size) {
                if (err) _snprintf(err, errcap, "zip 条目偏移越界");
                return -1;
            }
            const unsigned char* lh = z->data + lho;
            if (rd32(lh) != 0x04034b50u) {
                if (err) _snprintf(err, errcap, "zip 本地头损坏");
                return -1;
            }
            int lnlen = (int)rd16(lh + 26);
            int lelen = (int)rd16(lh + 28);
            long dataOff = (long)lho + 30 + lnlen + lelen;
            if (dataOff < 0 || dataOff + (long)csize > (long)z->size) {
                if (err) _snprintf(err, errcap, "zip 数据越界");
                return -1;
            }

            if (method == 0) {
                if ((int)csize > cap) {
                    if (err) _snprintf(err, errcap, "xlsx 内部数据过大");
                    return -1;
                }
                unsigned char* buf = (unsigned char*)malloc((size_t)csize + 1);
                if (!buf) return -1;
                memcpy(buf, z->data + dataOff, csize);
                buf[csize] = 0;
                *out = buf;
                return (int)csize;
            }

            int limit = cap;
            if (usize > 0 && (int)usize < limit) limit = (int)usize;
            int got = lms_inflate(z->data + dataOff, (int)csize, out, limit);
            if (got < 0) {
                if (err) _snprintf(err, errcap, "解压 xlsx 内容失败（文件可能损坏）");
                return -1;
            }
            return got;
        }

        p += 46 + nlen + elen + clen;
    }

    if (err) _snprintf(err, errcap, "xlsx 里缺少 %s", name);
    return -1;
}
