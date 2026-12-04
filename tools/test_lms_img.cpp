/* 图片链路自测：剪贴板 CF_DIB → 解码 → 缩放 → PNG 编码 → 读回。
   直接把 lms_img.cpp 编进来，util_logf 用空实现，避免拉一串依赖。

   用法：msbuild / cl 编译后运行，退出码 0 表示通过。
       cl /nologo /TP /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS ^
          /DWIN32_LEAN_AND_MEAN /Fe:test_lms_img.exe tools\test_lms_img.cpp ^
          /link gdiplus.lib ole32.lib user32.lib gdi32.lib shell32.lib
*/
#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <objidl.h>
#include <stdio.h>
#include <string.h>

/* util.h 里的日志函数，这里给个空实现 */
extern "C" void util_logf(int level, const char* fmt, ...) { (void)level; (void)fmt; }

/* 把真正的实现编进来 */
#include "../src/lms_img.cpp"

static int fail(const char* what) {
    printf("FAIL: %s\n", what);
    return 1;
}

/* 造一张 64x48 的 24 位 DIB（自上而下，和剪贴板里的格式一致） */
static bool put_dib(HGLOBAL* out) {
    const int W = 64, H = 48;
    int row = ((W * 3 + 3) / 4) * 4;
    int pixels = row * H;
    BITMAPINFOHEADER hd;
    ZeroMemory(&hd, sizeof(hd));
    hd.biSize = sizeof(hd);
    hd.biWidth = W;
    hd.biHeight = -H;               /* 负数 = 自上而下 */
    hd.biPlanes = 1;
    hd.biBitCount = 24;
    hd.biCompression = BI_RGB;
    hd.biSizeImage = pixels;

    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(hd) + pixels);
    if (!h) return false;
    unsigned char* p = (unsigned char*)GlobalLock(h);
    memcpy(p, &hd, sizeof(hd));
    unsigned char* px = p + sizeof(hd);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            px[y * row + x * 3 + 0] = (unsigned char)(x * 4);
            px[y * row + x * 3 + 1] = (unsigned char)(y * 5);
            px[y * row + x * 3 + 2] = 200;
        }
    }
    GlobalUnlock(h);
    *out = h;
    return true;
}

int main(void) {
    if (!lms_img_init()) return fail("GdiplusStartup");

    HGLOBAL hg = NULL;
    if (!put_dib(&hg)) return fail("build DIB");

    if (!OpenClipboard(NULL)) return fail("OpenClipboard");
    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, hg)) {
        CloseClipboard();
        return fail("SetClipboardData");
    }
    CloseClipboard();

    lms_img_t img;
    ZeroMemory(&img, sizeof(img));
    char err[128] = "";
    int rc = lms_img_from_clipboard(&img, err, sizeof(err));
    if (rc != 0) {
        printf("FAIL: lms_img_from_clipboard rc=%d err=%s\n", rc, err);
        return 1;
    }
    printf("OK  : imported %d bytes png, %dx%d\n", img.len, img.w, img.h);

    /* PNG 头：89 50 4E 47 */
    if (img.len < 8 || memcmp(img.png, "\x89PNG", 4) != 0)
        return fail("not a PNG");

    /* 画一遍，确认解码回去没问题 */
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateCompatibleBitmap(dc, 200, 150);
    HGDIOBJ old = SelectObject(dc, bmp);
    RECT rc2 = { 0, 0, 200, 150 };
    lms_img_draw_thumb(dc, &img, rc2);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    printf("OK  : draw_thumb survived\n");

    lms_img_free(&img);
    lms_img_shutdown();
    printf("ALL OK\n");
    return 0;
}
