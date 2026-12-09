/* 纯函数层单元自检（手工回归用）：协议编解码 / 帧 / 版本比较 / HMAC 派生 /
   RTF 白名单与纯文本提取 / zip+xlsx 解析 / CSV 名单解析。
   需要 MSVC：tools\build_unit_check.bat 编译并运行。断言失败返回非零。
   适合下限：不启动窗口、不联网、不写日志文件（日志落 OutputDebugString）。 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_net.h"
#include "lms_rich.h"
#include "lms_roster.h"
#include "lms_xlsx.h"
#include "lms_proto.h"
#include "util.h"

static int g_fail = 0, g_total = 0;
#define CHECK(cond, name) do { \
    g_total++; \
    if (!(cond)) { printf("[FAIL] %s\n", name); g_fail++; } \
    else printf("[ok] %s\n", name); \
} while (0)

int main(int argc, char** argv) {
    const char* fx = (argc > 1) ? argv[1] : "tools/fixtures";
    printf("unit_check fixtures=%s\n", fx);

    /* ---- base64 ---- */
    {
        const unsigned char raw[] = { 0x00, 0x01, 0x02, 0xFD, 0xFE, 0xFF, 0x41 };
        char* enc = lms_b64_encode(raw, (int)sizeof(raw));
        CHECK(enc != NULL, "b64 encode");
        unsigned char dec[32] = { 0 };
        int n = enc ? lms_b64_decode(enc, dec, (int)sizeof(dec)) : -1;
        CHECK(n == (int)sizeof(raw) && memcmp(dec, raw, sizeof(raw)) == 0, "b64 roundtrip");
        CHECK(lms_b64_decode("!!!not-b64!!!", dec, (int)sizeof(dec)) == -1, "b64 reject bad chars");
        CHECK(lms_b64_decode(enc ? enc : "", dec, 3) == -1, "b64 reject small cap");
        free(enc);
    }

    /* ---- 帧：半截 / 超长长度头 ---- */
    {
        lms_buf_t b; lms_buf_init(&b);
        char out[LMS_MAX_FRAME + 1];
        CHECK(lms_frame_push(&b, "PING\nx=1", 8), "frame push");
        /* 只喂半帧：pop 应返回 0（还不够） */
        lms_buf_t h; lms_buf_init(&h);
        char half[6];
        memcpy(half, b.p, 6);
        lms_buf_append(&h, half, 6);
        CHECK(lms_frame_pop(&h, out, sizeof(out)) == 0, "frame pop half -> need more");
        lms_buf_free(&h);
        CHECK(lms_frame_pop(&b, out, sizeof(out)) == 1 &&
              strcmp(out, "PING\nx=1") == 0, "frame pop full");
        /* 长度头声明超上限：一律 -1，不等数据 */
        unsigned char hdr[4] = { 0x7F, 0xFF, 0xFF, 0xFF };
        lms_buf_t bad; lms_buf_init(&bad);
        lms_buf_append(&bad, hdr, 4);
        CHECK(lms_frame_pop(&bad, out, sizeof(out)) == -1, "frame pop oversize len rejected");
        lms_buf_free(&bad);
        lms_buf_free(&b);
    }

    /* ---- msg 转义往返 ---- */
    {
        lms_msg_t m; lms_msg_init(&m, "MSG");
        lms_msg_add(&m, "body", "a\nb\\c\rd");
        char v[64] = "";
        CHECK(lms_msg_get((const char*)m.b.p, "body", v, sizeof(v)) &&
              strcmp(v, "a\nb\\c\rd") == 0, "msg escape roundtrip");
        lms_msg_free(&m);
        const char* p = "T\nk=99999999999999999999\nneg=-5\n";
        CHECK(lms_msg_get_int(p, "k", 7) == 2147483647, "msg get_int clamps huge");
        CHECK(lms_msg_get_int(p, "neg", 7) == -5, "msg get_int negative");
        CHECK(lms_msg_get_int(p, "missing", 42) == 42, "msg get_int default");
    }

    /* ---- 版本比较 ---- */
    CHECK(util_vercmp("1.10.0.0", "1.9.9.9") > 0, "vercmp 1.10 > 1.9 (numeric)");
    CHECK(util_vercmp("1.2.1.0", "1.2.1.0") == 0, "vercmp equal");
    CHECK(util_vercmp("1.2.1.0", "1.2.1") == 0, "vercmp missing segment = 0");
    CHECK(util_vercmp("2.0.0.0", "1.9.9.9") > 0, "vercmp major");

    /* ---- HMAC 派生确定性 ---- */
    {
        unsigned char k1[32], k2[32];
        char h1[65] = "", h2[65] = "", h3[65] = "";
        CHECK(lms_derive_key("secret-token", LMS_AUTH_LABEL, k1), "derive key");
        CHECK(lms_derive_key("secret-token", LMS_AUTH_LABEL, k2) &&
              memcmp(k1, k2, 32) == 0, "derive deterministic");
        CHECK(lms_hmac_hex(k1, "T" "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", h1, sizeof(h1)), "hmac hex 1");
        CHECK(lms_hmac_hex(k1, "T" "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", h2, sizeof(h2)) &&
              strcmp(h1, h2) == 0 && strlen(h1) == 64, "hmac deterministic");
        unsigned char kBad[32];
        CHECK(lms_derive_key("other-token", LMS_AUTH_LABEL, kBad) &&
              lms_hmac_hex(kBad, "T" "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", h3, sizeof(h3)) &&
              strcmp(h1, h3) != 0, "hmac differs by token");
        CHECK(!lms_derive_key("", LMS_AUTH_LABEL, k1), "derive rejects empty token");
        /* RFC 4231 Test Case 1：key=20x0x0b, data="Hi There" */
        {
            unsigned char rk[20];
            unsigned char mac[32];
            memset(rk, 0x0b, sizeof(rk));
            CHECK(util_hmac_sha256(rk, 20, (const unsigned char*)"Hi There", 8, mac),
                  "hmac rfc4231 computes");
            char rhex[65] = "";
            lms_hex_encode(mac, 32, rhex);
            CHECK(strcmp(rhex,
                "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7") == 0,
                "hmac rfc4231 tc1 vector");
        }
    }

    /* ---- RTF sanitize ---- */
    {
        char* clean = NULL; int cl = 0;
        const char* good = "{\\rtf1\\ansi \\b bold\\b0 plain}";
        CHECK(lms_rich_sanitize(good, (int)strlen(good), &clean, &cl) == 0 && clean != NULL,
              "rtf sanitize accepts plain");
        free(clean); clean = NULL;
        const char* bad1 = "{\\rtf1 {\\object\\objdata 0102}}";
        CHECK(lms_rich_sanitize(bad1, (int)strlen(bad1), &clean, &cl) != 0,
              "rtf sanitize rejects object");
        const char* bad2 = "{\\rtf1 {\\pict\\pngblip abc}}";
        CHECK(lms_rich_sanitize(bad2, (int)strlen(bad2), &clean, &cl) != 0,
              "rtf sanitize rejects pict");
        const char* esc = "{\\rtf1 \\{not-a-group object\\}}";
        CHECK(lms_rich_sanitize(esc, (int)strlen(esc), &clean, &cl) == 0,
              "rtf sanitize ignores escaped braces");
        free(clean);
    }

    /* ---- RTF -> 纯文本 ---- */
    {
        char out[256] = "";
        /* \u20013 = U+4E2D '中'; \par 换行; \'hh 是 GBK 字节 */
        const char* rtf = "{\\rtf1\\ansi \\u20013\\'3f? a\\par b}";
        lms_rich_to_plain(rtf, (int)strlen(rtf), out, sizeof(out));
        /* '中' 的 UTF-8 = E4 B8 AD */
        CHECK(strstr(out, "\xE4\xB8\xAD") != NULL, "rtf plain unicode CJK");
        CHECK(strchr(out, '\n') != NULL, "rtf plain par newline");
    }

    /* ---- CSV 名单 ---- */
    {
        char path[512];
        _snprintf(path, sizeof(path), "%s\\roster.csv", fx);
        static lms_roster_row_t rows[LMS_MAX_ROSTER];
        char err[256] = "";
        int n = lms_roster_load(path, rows, LMS_MAX_ROSTER, err, sizeof(err));
        CHECK(n == 2, "csv roster rows == 2");
        if (n >= 1) {
            CHECK(strcmp(rows[0].sid, "S401") == 0, "csv sid");
            CHECK(strcmp(rows[0].ip, "192.168.11.135") == 0, "csv ip");
        }
    }

    /* ---- xlsx 名单（zip+inflate+共享字符串）---- */
    {
        char path[512];
        _snprintf(path, sizeof(path), "%s\\roster-basic.xlsx", fx);
        static lms_roster_row_t rows[LMS_MAX_ROSTER];
        char err[256] = "";
        int n = lms_xlsx_roster(path, rows, LMS_MAX_ROSTER, err, sizeof(err));
        CHECK(n == 2, "xlsx roster rows == 2");
        if (n >= 2) {
            CHECK(strcmp(rows[0].sid, "S001") == 0 && strcmp(rows[0].ip, "192.168.10.3") == 0,
                  "xlsx first row sid/ip");
            CHECK(strcmp(rows[1].sid, "S002") == 0, "xlsx second row sid");
        }
    }

    printf("unit_check: %d/%d passed\n", g_total - g_fail, g_total);
    return g_fail ? 1 : 0;
}
