// 验证根因：无 SS_NOTIFY 的 STATIC 子控件在 WM_NCHITTEST 上返回什么。
// 返回 HTTRANSPARENT(-1) 时，鼠标消息会穿透给父窗口，
// 子类过程永远收不到 WM_LBUTTONDOWN —— 这正是"点缩略图没反应"的原因。
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")
#include <stdio.h>

#define ID_BAR 3005

static int g_child_down = 0;
static int g_parent_down = 0;

static LRESULT CALLBACK BarProc(HWND h, UINT m, WPARAM w, LPARAM l,
                                UINT_PTR id, DWORD_PTR ref) {
    if (m == WM_LBUTTONDOWN) { g_child_down++; return 0; }
    (void)id; (void)ref; (void)w;
    return DefSubclassProc(h, m, w, l);
}

static LRESULT CALLBACK ParentProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_LBUTTONDOWN) { g_parent_down++; return 0; }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK TopProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static const char* HtName(LRESULT r) {
    if (r == HTTRANSPARENT) return "HTTRANSPARENT(-1) -> 点击穿透给父窗口";
    if (r == HTCLIENT)      return "HTCLIENT(1) -> 点击留在本窗口";
    if (r == HTNOWHERE)     return "HTNOWHERE(0)";
    return "其它值";
}

int main(void) {
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = TopProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"ProbeTop";
    RegisterClassW(&wc);

    wc.lpfnWndProc = ParentProc;
    wc.lpszClassName = L"ProbeParent";
    RegisterClassW(&wc);

    HWND top = CreateWindowExW(0, L"ProbeTop", L"STATIC 命中测试探针",
                               WS_OVERLAPPEDWINDOW, 100, 100, 420, 320,
                               NULL, NULL, wc.hInstance, NULL);
    if (!top) { printf("top window failed\n"); return 1; }
    ShowWindow(top, SW_SHOW);
    UpdateWindow(top);

    HWND parent = CreateWindowExW(0, L"ProbeParent", L"", WS_CHILD | WS_VISIBLE,
                                  10, 10, 380, 260, top, NULL, wc.hInstance, NULL);

    const DWORD styles[2] = { WS_CHILD | WS_VISIBLE,
                              WS_CHILD | WS_VISIBLE | SS_NOTIFY };
    const char* names[2] = { "修复前 WS_CHILD|WS_VISIBLE       ",
                             "修复后 + SS_NOTIFY               " };

    for (int k = 0; k < 2; k++) {
        HWND bar = CreateWindowExW(0, L"STATIC", L"",
                                   styles[k], 5, 5, 88, 64, parent,
                                   (HMENU)(INT_PTR)ID_BAR, wc.hInstance, NULL);
        SetWindowSubclass(bar, BarProc, 1, 0);

        LRESULT ht = SendMessageW(bar, WM_NCHITTEST, 0, MAKELPARAM(10, 10));
        printf("%s style=0x%08lX\n", names[k], (unsigned long)styles[k]);
        printf("    WM_NCHITTEST       -> %s\n", HtName(ht));

        RECT r; GetWindowRect(bar, &r);
        POINT pt = { (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
        HWND hit = WindowFromPoint(pt);
        printf("    WindowFromPoint    -> %s\n",
               (hit == bar) ? "图片区自己（点击可达，预览能打开）" :
               (hit == parent) ? "父窗口（点击被穿透，预览打不开）" :
               (hit == NULL) ? "桌面上没窗口" : "其它窗口");

        // 模拟用户点击落点：消息只会投给命中的那个窗口
        g_child_down = g_parent_down = 0;
        if (hit) SendMessageW(hit, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
        printf("    点击落点分配       -> 图片区收到=%d  父窗口收到=%d\n\n",
               g_child_down, g_parent_down);

        RemoveWindowSubclass(bar, BarProc, 1);
        DestroyWindow(bar);
    }

    DestroyWindow(parent);
    DestroyWindow(top);
    return 0;
}
