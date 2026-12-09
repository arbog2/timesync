#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lms_img.h"
#include "util.h"

/* gdiplus.h 只提供 C++ 接口（namespace Gdiplus），这个模块因此单独用
   C++ 编译；对外仍然是 extern "C" 的纯 C 函数，其余 .c 文件不受影响。

   这里统一走 DllExports 里的扁平 API（Gdip*）：C++ 包装类在 SDK 里拆成了
   声明 + inline 实现两半，用起来比类更直白，也不会因为哪个构造函数签名
   对不上而卡住。 */
using namespace Gdiplus;
namespace Gdip = Gdiplus::DllExports;

#pragma comment(lib, "gdiplus.lib")

/* 课堂投影够用的上限：1920 长边、512KB PNG。再大传输和内存都不划算。 */
#define IMG_MAX_SIDE   1920
#define IMG_MAX_BYTES  LMS_MAX_IMG_BYTES



static ULONG_PTR s_token;
static bool      s_ready;

bool lms_img_init(void) {
    if (s_ready) return true;
    GdiplusStartupInput in;
    memset(&in, 0, sizeof(in));
    in.GdiplusVersion = 1;
    in.DebugEventCallback = NULL;
    in.SuppressBackgroundThread = FALSE;
    in.SuppressExternalCodecs = TRUE;
    if (GdiplusStartup(&s_token, &in, NULL) != Ok) {
        LOG_WARN("lms-img: GdiplusStartup failed");
        return false;
    }
    s_ready = true;
    return true;
}

void lms_img_shutdown(void) {
    if (!s_ready) return;
    GdiplusShutdown(s_token);
    s_ready = false;
}

void lms_img_free(lms_img_t* img) {
    if (!img) return;
    if (img->png) free(img->png);
    img->png = NULL;
    img->len = img->w = img->h = 0;
}

/* C++ 下 IStream 是纯虚接口，没有 lpVtbl 成员，释放只能自己走 vtable。 */
static void com_release(IUnknown* p) {
    if (!p) return;
    typedef ULONG (STDMETHODCALLTYPE *PFN_REL)(IUnknown*);
    PFN_REL rel = (PFN_REL)(*(void***)p)[2];
    rel(p);
}

static bool png_clsid(CLSID* out) {
    UINT num = 0, size = 0;
    if (Gdip::GdipGetImageEncodersSize(&num, &size) != Ok || size == 0) return false;
    ImageCodecInfo* info = (ImageCodecInfo*)malloc(size);
    if (!info) return false;
    bool ok = false;
    if (Gdip::GdipGetImageEncoders(num, size, info) == Ok) {
        for (UINT i = 0; i < num; i++) {
            if (wcscmp(info[i].MimeType, L"image/png") == 0) {
                *out = info[i].Clsid;
                ok = true;
                break;
            }
        }
    }
    free(info);
    return ok;
}

/* 位图编码成 PNG 字节。调用方 free out->png。 */
static int encode_png(Gdiplus::GpImage* src, lms_img_t* out) {
    if (!src || !out) return -2;
    CLSID clsid;
    if (!png_clsid(&clsid)) return -2;

    IStream* st = NULL;
    if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &st)) || !st) return -4;

    int rc = -2;
    if (Gdip::GdipSaveImageToStream(src, st, &clsid, NULL) == Ok) {
        HGLOBAL hg = NULL;
        if (SUCCEEDED(GetHGlobalFromStream(st, &hg)) && hg) {
            SIZE_T sz = GlobalSize(hg);
            if (sz > 0) {
                void* p = GlobalLock(hg);
                if (p) {
                    unsigned char* buf = (unsigned char*)malloc(sz);
                    if (!buf) {
                        rc = -4;
                    } else {
                        memcpy(buf, p, sz);
                        out->png = buf;
                        out->len = (int)sz;
                        rc = 0;
                    }
                    GlobalUnlock(hg);
                }
            }
        }
    }
    com_release((IUnknown*)st);
    return rc;
}

/* 长边超限时等比缩小；返回的 Image 由调用者 GdipDisposeImage。 */
static Gdiplus::GpImage* fit_image(Gdiplus::GpImage* src, UINT* ow, UINT* oh) {
    UINT w = 0, h = 0;
    if (Gdip::GdipGetImageWidth(src, &w) != Ok ||
        Gdip::GdipGetImageHeight(src, &h) != Ok || !w || !h)
        return NULL;

    if (w <= IMG_MAX_SIDE && h <= IMG_MAX_SIDE) {
        *ow = w;
        *oh = h;
        return src;
    }
    double s = (double)IMG_MAX_SIDE / (double)(w > h ? w : h);
    UINT nw = (UINT)(w * s), nh = (UINT)(h * s);
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;

    Gdiplus::GpBitmap* dst = NULL;
    if (Gdip::GdipCreateBitmapFromScan0((INT)nw, (INT)nh, 0,
                                        PixelFormat32bppARGB, NULL, &dst) != Ok)
        return NULL;

    Gdiplus::GpGraphics* g = NULL;
    if (Gdip::GdipGetImageGraphicsContext((Gdiplus::GpImage*)dst, &g) == Ok) {
        Gdip::GdipSetInterpolationMode(g, InterpolationModeHighQualityBicubic);
        Gdip::GdipSetPixelOffsetMode(g, PixelOffsetModeHighQuality);
        Gdip::GdipDrawImageRectI(g, src, 0, 0, (INT)nw, (INT)nh);
        Gdip::GdipDeleteGraphics(g);
    }
    Gdip::GdipDisposeImage((Gdiplus::GpImage*)src);
    *ow = nw;
    *oh = nh;
    return (Gdiplus::GpImage*)dst;
}

/* 统一出口：缩放到限内 → 编码 PNG → 必要时再缩一档压体积。 */
static int finish(Gdiplus::GpImage* src, lms_img_t* out) {
    if (!src || !out) return -2;
    UINT w = 0, h = 0;
    Gdiplus::GpImage* fit = fit_image(src, &w, &h);
    if (!fit) return -2;

    lms_img_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    int rc = encode_png(fit, &tmp);
    if (rc != 0) {
        Gdip::GdipDisposeImage(fit);
        return rc;
    }

    /* 还是超限就缩到 60% 再来一次；再不行就放弃，别把超大图塞进协议。
       缩放源用 fit 本身——此前这里在 DisposeImage(fit) 之后还拿 fit 绘制，
       是 use-after-dispose，超限图片进来必触发。fit 必须活到最后一次绘制
       用完，统一在本函数末尾（或失败出口）释放。 */
    if (tmp.len > IMG_MAX_BYTES) {
        int nw = (int)(w * 0.6), nh = (int)(h * 0.6);
        if (nw >= 80 && nh >= 80) {
            Gdiplus::GpBitmap* shrunk = NULL;
            if (Gdip::GdipCreateBitmapFromScan0(nw, nh, 0, PixelFormat32bppARGB, NULL, &shrunk) == Ok) {
                Gdiplus::GpGraphics* g = NULL;
                if (Gdip::GdipGetImageGraphicsContext((Gdiplus::GpImage*)shrunk, &g) == Ok) {
                    Gdip::GdipSetInterpolationMode(g, InterpolationModeHighQualityBicubic);
                    Gdip::GdipDrawImageRectI(g, fit, 0, 0, nw, nh);
                    Gdip::GdipDeleteGraphics(g);
                }
                lms_img_t t2;
                memset(&t2, 0, sizeof(t2));
                int r2 = encode_png((Gdiplus::GpImage*)shrunk, &t2);
                Gdip::GdipDisposeImage((Gdiplus::GpImage*)shrunk);
                if (r2 == 0) {
                    lms_img_free(&tmp);
                    tmp = t2;
                    w = nw;
                    h = nh;
                }
            }
        }
    }

    Gdip::GdipDisposeImage(fit);
    if (tmp.len > IMG_MAX_BYTES) {
        lms_img_free(&tmp);
        return -3;
    }
    tmp.w = (int)w;
    tmp.h = (int)h;
    *out = tmp;
    return 0;
}

int lms_img_from_hbitmap(HBITMAP hbm, lms_img_t* out) {
    if (!hbm || !out) return -2;
    if (!lms_img_init()) return -2;
    memset(out, 0, sizeof(*out));

    Gdiplus::GpBitmap* bmp = NULL;
    if (Gdip::GdipCreateBitmapFromHBITMAP(hbm, NULL, &bmp) != Ok || !bmp) return -2;
    return finish((Gdiplus::GpImage*)bmp, out);
}

int lms_img_from_file(const char* utf8_path, lms_img_t* out, char* err, int errcap) {
    if (!utf8_path || !out) return -2;
    if (!lms_img_init()) {
        if (err && errcap > 0) strcpy(err, "图片组件初始化失败");
        return -2;
    }
    memset(out, 0, sizeof(*out));

    WCHAR wp[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wp, MAX_PATH)) return -2;

    Gdiplus::GpBitmap* bmp = NULL;
    if (Gdip::GdipCreateBitmapFromFile(wp, &bmp) != Ok || !bmp) {
        if (err && errcap > 0) strcpy(err, "这张图片无法识别");
        return -2;
    }
    int rc = finish((Gdiplus::GpImage*)bmp, out);
    if (rc != 0 && err && errcap > 0)
        strcpy(err, rc == -3 ? "图片太大，压缩后仍超限" : "图片解码失败");
    return rc;
}

/* CF_DIB 的位数据紧跟在 BITMAPINFOHEADER 和调色板之后 */
static HBITMAP hbitmap_from_dib(const BITMAPINFO* bi) {
    if (!bi) return NULL;
    HDC screen = GetDC(NULL);
    if (!screen) return NULL;

    const BITMAPINFOHEADER* hd = &bi->bmiHeader;
    int pal = 0;
    if (hd->biBitCount <= 8)
        pal = hd->biClrUsed ? (int)hd->biClrUsed : (1 << hd->biBitCount);

    const BYTE* bits = (const BYTE*)bi + hd->biSize + (size_t)pal * sizeof(RGBQUAD);

    /* 剪贴板里的 CF_DIB 通常是"自上而下"（biHeight 为负），而 CreateDIBitmap
       按"自下而上"解释像素。直接传进去会上下颠倒，这里先翻成 bottom-up。 */
    int w = hd->biWidth;
    int h = hd->biHeight;
    int bpp = hd->biBitCount;
    int stride = ((w * bpp + 31) / 32) * 4;

    BYTE* flip = NULL;
    if (h < 0) {
        h = -h;
        flip = (BYTE*)malloc((size_t)stride * (size_t)h);
        if (flip) {
            for (int y = 0; y < h; y++)
                memcpy(flip + (size_t)y * stride,
                       bits + (size_t)(h - 1 - y) * stride, (size_t)stride);
            bits = flip;
        }
    }

    BITMAPINFOHEADER hb = *hd;
    hb.biHeight = h;
    HBITMAP hbm = CreateDIBitmap(screen, &hb, CBM_INIT, bits, bi, DIB_RGB_COLORS);
    if (flip) free(flip);
    ReleaseDC(NULL, screen);
    return hbm;
}

static bool image_ext(const WCHAR* path) {
    const WCHAR* dot = wcsrchr(path, L'.');
    if (!dot) return false;
    return _wcsicmp(dot, L".png") == 0 || _wcsicmp(dot, L".jpg") == 0 ||
           _wcsicmp(dot, L".jpeg") == 0 || _wcsicmp(dot, L".bmp") == 0 ||
           _wcsicmp(dot, L".gif") == 0;
}

int lms_img_from_clipboard(lms_img_t* out, char* err, int errcap) {
    if (!out) return -2;
    memset(out, 0, sizeof(*out));
    if (!lms_img_init()) return -2;

    /* 顺序不能反：从 Word 复制"带图的一段话"时，剪贴板里同时有图片和
       CF_UNICODETEXT。有文字就应当按文字粘，否则用户精心复制的排版会被
       一张附图顶掉。只有剪贴板里真的没有文字时，才把图片当主角。 */
    if (IsClipboardFormatAvailable(CF_UNICODETEXT) ||
        IsClipboardFormatAvailable(CF_TEXT)) {
        return -1;
    }
    if (!IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(CF_HDROP)) {
        LOG_WARN("lms-img: clipboard has neither CF_DIB nor CF_HDROP");
        return -1;
    }

    if (!OpenClipboard(NULL)) {
        LOG_WARN("lms-img: OpenClipboard failed");
        return -1;
    }
    int rc = -1;

    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE h = GetClipboardData(CF_HDROP);
        if (h) {
            HDROP drop = (HDROP)h;
            UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
            for (UINT i = 0; i < n; i++) {
                WCHAR f[MAX_PATH];
                if (!DragQueryFileW(drop, i, f, MAX_PATH)) continue;
                if (!image_ext(f)) continue;
                char u8[MAX_PATH * 3];
                if (!WideCharToMultiByte(CP_UTF8, 0, f, -1, u8, sizeof(u8), NULL, NULL)) continue;
                rc = lms_img_from_file(u8, out, err, errcap);
                if (rc == 0) break;
            }
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE h = GetClipboardData(CF_DIB);
        if (h) {
            const BITMAPINFO* bi = (const BITMAPINFO*)GlobalLock(h);
            if (bi) {
                HBITMAP hbm = hbitmap_from_dib(bi);
                GlobalUnlock(h);
                if (hbm) {
                    rc = lms_img_from_hbitmap(hbm, out);
                    DeleteObject(hbm);
                    LOG_INFO("lms-img: CF_DIB import rc=%d", rc);
                    if (rc != 0 && err && errcap > 0) strcpy(err, "这张图片无法识别");
                } else {
                    LOG_WARN("lms-img: CreateDIBitmap failed");
                }
            }
        }
    }

    CloseClipboard();
    return rc;
}

/* 解码前先看 PNG 头部声明的尺寸：字节数小不代表像素少（高度压缩的纯色大图
   头部可声明上亿像素），GDI+ 真解码会先按声明尺寸分配。协议图片恒为 PNG，
   这里只认 IHDR；读不出的（截断/非 PNG）一律拒绝解码。 */
static bool png_dims_ok(const unsigned char* png, int len) {
    static const unsigned char SIG[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (!png || len < 24 || memcmp(png, SIG, 8) != 0 ||
        memcmp(png + 12, "IHDR", 4) != 0) return false;
    unsigned w = ((unsigned)png[16] << 24) | ((unsigned)png[17] << 16) |
                 ((unsigned)png[18] << 8) | (unsigned)png[19];
    unsigned h = ((unsigned)png[20] << 24) | ((unsigned)png[21] << 16) |
                 ((unsigned)png[22] << 8) | (unsigned)png[23];
    if (w == 0 || h == 0) return false;
    if (w > 16000 || h > 16000) return false;
    if ((unsigned long long)w * (unsigned long long)h > 64000000ULL) return false; /* 64MP */
    return true;
}

bool lms_img_size(const lms_img_t* img, int* w, int* h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (!img || !img->png || img->len <= 0) return false;
    if (!png_dims_ok(img->png, img->len)) return false;
    if (img->w > 0 && img->h > 0) {
        if (w) *w = img->w;
        if (h) *h = img->h;
        return true;
    }
    if (!lms_img_init()) return false;

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)img->len);
    if (!hg) return false;
    void* p = GlobalLock(hg);
    if (!p) { GlobalFree(hg); return false; }
    memcpy(p, img->png, (size_t)img->len);
    GlobalUnlock(hg);

    IStream* st = NULL;
    if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &st)) || !st) {
        GlobalFree(hg);
        return false;
    }
    bool ok = false;
    Gdiplus::GpBitmap* bmp = NULL;
    if (Gdip::GdipCreateBitmapFromStream(st, &bmp) == Ok && bmp) {
        UINT iw = 0, ih = 0;
        if (Gdip::GdipGetImageWidth((Gdiplus::GpImage*)bmp, &iw) == Ok &&
            Gdip::GdipGetImageHeight((Gdiplus::GpImage*)bmp, &ih) == Ok &&
            iw > 0 && ih > 0) {
            if (w) *w = (int)iw;
            if (h) *h = (int)ih;
            ok = true;
        }
        Gdip::GdipDisposeImage((Gdiplus::GpImage*)bmp);
    }
    com_release((IUnknown*)st);
    return ok;
}

void lms_img_draw_thumb(HDC dc, const lms_img_t* img, RECT rc) {
    /* 注意：这里不能要求 img->w/h 有效。学生端的 payload 是网络组装出来的，
       w/h 属于"可缺省的元数据"；只凭 PNG 本身解码就能画。曾经因为
       w/h 为 0 在这里直接 return，结果是缩略图格子全空白。 */
    if (!dc || !img || !img->png || img->len <= 0) return;
    if (img->len > LMS_MAX_IMG_BYTES) return;   /* 长度异常说明数据已被破坏，别硬解 */
    if (!png_dims_ok(img->png, img->len)) return; /* 字节小也可能声明巨图，先看 IHDR */
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (!lms_img_init()) return;

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)img->len);
    if (!hg) return;
    void* p = GlobalLock(hg);
    if (!p) { GlobalFree(hg); return; }
    memcpy(p, img->png, (size_t)img->len);
    GlobalUnlock(hg);

    IStream* st = NULL;
    if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &st)) || !st) {
        GlobalFree(hg);
        return;
    }

    Gdiplus::GpBitmap* bmp = NULL;
    if (Gdip::GdipCreateBitmapFromStream(st, &bmp) == Ok && bmp) {
        UINT iw = 0, ih = 0;
        Gdip::GdipGetImageWidth((Gdiplus::GpImage*)bmp, &iw);
        Gdip::GdipGetImageHeight((Gdiplus::GpImage*)bmp, &ih);
        if (!iw || !ih) {                 /* 取不到就退回元数据 */
            iw = (img->w > 0) ? (UINT)img->w : 0;
            ih = (img->h > 0) ? (UINT)img->h : 0;
        }

        int w = rc.right - rc.left, hh = rc.bottom - rc.top;
        if (iw && ih) {
            double sx = (double)w / (double)iw;
            double sy = (double)hh / (double)ih;
            double s = sx < sy ? sx : sy;
            int dw = (int)(iw * s), dh = (int)(ih * s);
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;
            int dx = rc.left + (w - dw) / 2;
            int dy = rc.top + (hh - dh) / 2;

            Gdiplus::GpGraphics* g = NULL;
            if (Gdip::GdipCreateFromHDC(dc, &g) == Ok) {
                Gdip::GdipSetInterpolationMode(g, InterpolationModeHighQualityBicubic);
                Gdip::GdipSetPixelOffsetMode(g, PixelOffsetModeHighQuality);
                Gdip::GdipDrawImageRectI(g, (Gdiplus::GpImage*)bmp, dx, dy, dw, dh);
                Gdip::GdipDeleteGraphics(g);
            }
        }
    } else {
        LOG_WARN("lms-img: thumb decode failed (%d bytes)", img->len);
    }
    if (bmp) Gdip::GdipDisposeImage((Gdiplus::GpImage*)bmp);
    com_release((IUnknown*)st);
}
