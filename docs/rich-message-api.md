# 富文本消息：接口契约

## 实现状态（2026-12-03 已落地，2026-12-04 修订）

下面这份接口契约写于设计阶段，与最终实现有出入。**以本节为准**，
下面各节保留作为设计推导过程。

2026-12-04 的两处修订已并入本节：**取消消息标题**、**学生端点缩略图无反应**（`SS_NOTIFY`）。
后者是本次唯一的功能缺陷，详见「图片区的命中测试」一节。

**模块命名变动**：设计阶段写的 `lms_rich_edit_*` 系列（`lms_rich_edit.c`）最终没有单独成文件，
并入 `lms_teachrich.c` 并改名 `lms_teachrich_*`。下文各节保留旧名作为设计推导记录，
对照关系如下——查代码时请用右列。

| 设计阶段旧名 | 实际名称 | 所在文件 |
|---|---|---|
| `lms_rich_edit_init` / `_free` | `lms_teachrich_init` / 面板销毁时内部释放 | `src/lms_teachrich.c` |
| `lms_rich_edit_open` / `_close` | `lms_teachrich_create_body` / 随父窗口销毁 | 同上 |
| `lms_rich_edit_export` | `lms_teachrich_export` | 同上 |
| `lms_rich_edit_reset` | `lms_teachrich_reset` | 同上 |
| `lms_rich_edit_hwnd` | 创建时直接返回 HWND，无需再查 | 同上 |
| `lms_rich_img_add/_remove/_clear` | `lms_teachrich_import_clipboard` / `_import_file` / 图片条内点击删除 / `lms_teachrich_reset` | 同上 |
| `lms_rich_img_at` | `lms_teachrich_img_get(idx, &out)`（深拷贝） | 同上 |
| `lms_send_req_t` / `lms_send_resp_t` | 直接 8 个参数 + `lms_teacher_rich_degraded()` | `src/lms_teacher.c` |

### 实际接口清单

```c
/* src/lms_teachrich.h —— 教师端富文本编辑器 */
bool lms_teachrich_init(void);            /* 加载 Msftedit.dll，失败返回 false */
bool lms_teachrich_available(void);
HWND lms_teachrich_create_body(HWND parent, int id, int x, int y, int w, int h);
HWND lms_teachrich_create_bar(HWND parent, int id, int x, int y, int w, int h);
void lms_teachrich_create_toolbar(HWND parent, int x, int y, int h);
void lms_teachrich_attach(HWND rich);     /* 接管粘贴与拖放 */
void lms_teachrich_on_command(HWND rich, int id);
int  lms_teachrich_export(HWND rich, char** rtf, int* len, char* err, int errcap);
int  lms_teachrich_img_count(void);
int  lms_teachrich_img_get(int idx, lms_img_t* out);   /* 深拷贝，调用方 free */
void lms_teachrich_reset(void);
int  lms_teachrich_bar_height(void);      /* 无图片时为 0 */
/* 图片条内容变化（粘贴/拖入/删除/清空）的回调。界面必须靠它重排：
   条高是算出来的，从 0 变 N 行时没人重排，条就一直是 0 高。 */
void lms_teachrich_set_change_cb(void (*fn)(void));

/* src/lms_teacher.h —— 发送 */
typedef struct {
    const char*              rtf;
    int                      rtf_len;
    int                      img_n;
    struct { const unsigned char* png; int len, w, h; } img[LMS_MAX_MSG_IMG];
} lms_teacher_rich_t;

int  lms_teacher_send_rich(const char** ips, int n, bool all,
                           const char* title, const lms_teacher_rich_t* rich,
                           const char* plain, bool need_ack, bool sticky);
int  lms_teacher_rich_degraded(void);      /* 上次降级台数，读完即失效 */

/* 注：title 参数仍然保留（帧里也照发），但界面自 2026-12-04 起不再有标题输入框，
   调用方传 "" 即可。空标题必须放行——否则新教师端一条消息都发不出去。 */

/* src/lms_rich.h —— 共用 */
int      lms_rich_sanitize(const char* in, int in_len, char** out, int* out_len);
void     lms_rich_to_plain(const char* rtf, int len, char* out, int cap);
unsigned lms_rich_crc(const void* p, int n);

/* src/lms_img.h —— 共用（C++ 实现） */
bool lms_img_init(void);
int  lms_img_from_clipboard(lms_img_t* out, char* err, int errcap);
int  lms_img_from_file(const char* path, lms_img_t* out, char* err, int errcap);
void lms_img_draw_thumb(HDC dc, const lms_img_t* img, RECT rc);
/* 取像素尺寸：img->w/h 有效就直接用，否则解码 PNG 再取。预览窗靠它定窗口大小。 */
bool lms_img_size(const lms_img_t* img, int* w, int* h);
void lms_img_free(lms_img_t* img);
```

### 与初版设计的差异

| 项 | 初版设计 | 实际实现 | 原因 |
|---|---|---|---|
| 请求结构 | `lms_send_req_t` / `lms_send_resp_t` | 直接 8 个参数 + `lms_teacher_rich_degraded()` | 参数少，结构体多一层拷贝 |
| 编辑器打开 | `lms_rich_edit_open(cfg,...)` 传入已有 EDIT | `lms_teachrich_create_body()` 直接建 `RICHEDIT50W` | RichEdit 的窗口类在 `CreateWindowEx` 时固定，不能事后换类 |
| 工具条 | 预留正文上方 28px | 与「正文」标签同行右侧 | 垂直空间不够（正文区要留给正文和图片条） |
| 校验 | SHA-256 | CRC32 | TCP 本身可靠，只需防"长度算错组出半截内容" |
| 降级粒度 | 混合目标分别发两种格式 | 整条降级 | 同一条消息发两种帧类型会出现两张卡片 |
| 最小窗口高度 | 660 | 760 | 富文本区要放下工具条、正文（140px）和图片条 |
| 消息标题 | 有独立「标题」输入框 | **取消标题**，正文标签顶到面板上沿 | 学生端卡片本来就不显示标题，白占一行高度；`title` 字段仍留在帧里给老客户端 |
| 学生端卡片宽 | 400 | 440 | 88px 缩略图能排 3 列，6 张图正好 2 行 |
| 图片缩略图 | 172×120，每行 2 张 | 88×64，每行 3 张 | 卡片宽度有限，两行就能放下 6 张，正文留给文字 |
| 发送成功后 | 清空正文与图片 | **保留**正文与图片 | 老师连发相近内容是常态，清空等于重敲一遍 |
| 图片查看窗 | 屏幕 80% 等比缩放 | 82%×78%，小图最多放大 3 倍 | 留出任务栏与页脚的余量；小图放大过头全是马赛克 |
| 撤回确认 | 弹「撤回「标题」？」 | 弹「撤回最近一条消息？」 | 消息没有标题了，再引用标题只会显示占位文案 |

### 面板几何（460 宽，实际值）

| 项 | 值 |
|---|---|
| 面板宽 `msgW` | 460 |
| 内边距 / 内容宽 | 16 / 428 |
| 标题标签 / 输入 | **已取消**（没有这一行） |
| 正文标签 | `listTop + 44` |
| 工具条 | `cx + 44`、`listTop + 40`，7 个按钮（B/I/U/A+/A-/字色/•），高 24 |
| 正文框 | `listTop + 74`，高 = `typeY - 10 - bodyTop - 图片条高`，下限 60 |
| 图片条 | 正文框下方 4px，高 = 图片数决定的行数（每行 3 张 88x64，间距 6） |
| 学生端卡片 | 宽 440，顶留白 14 + 正文 + 8 + 图片区 + 页脚 44 |

### 关键调用时机

| 时刻 | 动作 |
|---|---|
| `build_att()` | `lms_teachrich_init()` → `create_body()` → `attach()` → `create_toolbar()` → `create_bar()` |
| 用户粘贴/拖图 | 子类化 WndProc 拦截 → `lms_img_from_clipboard/file()` → 入图片条 |
| 点发送 | `export()` → `lms_rich_sanitize()`（拒绝危险组）→ `lms_teacher_send_rich()` |
| 发送成功 | **不 reset**，正文与图片都保留，只刷新状态行与降级提示 |
| 发送失败 | **不动**编辑器和图片条，老师改一下就能重发 |
| 图片条内容变化 | `bar_refresh()` → `s_on_change()` → `PostMessage(WM_LMS_RICH_CHANGED)` → `layout_att()` |

> 图片条的重排必须走 `PostMessage`，不能在回调里直接 `layout_att()`：那会在
> RichEdit 处理 `WM_PASTE` 的过程中把它自己 `MoveWindow` 掉。

### 图片区的命中测试（2026-12-04 修复）

学生端卡片的图片区是一个 `STATIC` 子窗口 + `SetWindowSubclass`。**样式必须带
`SS_NOTIFY`**，否则 STATIC 的窗口过程对 `WM_NCHITTEST` 返回 `HTTRANSPARENT`，
鼠标点击直接穿透给卡片父窗口，子类过程永远收不到 `WM_LBUTTONDOWN`，
`img_view_open()` 一次都不会被调用——表现就是「点缩略图没反应」。

三处约束，缺一处都可能复发：

| 位置 | 要求 | 原因 |
|---|---|---|
| `rich_img_create()` | 样式含 `SS_NOTIFY` | 没它就没有 `HTCLIENT`，点击被穿透 |
| `ImgBarProc` | `WM_NCHITTEST` 显式 `return HTCLIENT` | 双保险：即使有人改动创建样式，子类过程仍能拿到点击 |
| `MsgCardProc` | `WM_LBUTTONDOWN` 兜底走 `card_img_click()` | 万一点击仍落到卡片，用屏幕坐标反查图片区矩形后补一次 |

命中测试与绘制**共用同一份几何**（`imgbar_hit_test()` 与 `WM_PAINT` 都按
`IMG_COLS`/`IMG_TH_W`/`IMG_TH_H`/`IMG_GAP` 算），任何一边单独改都会让"画在这、点在别处"。

> 复现与回归脚本：`tools/test_static_hittest.cpp`（无头验证命中行为）、
> `tools/e2e_img_preview.py`（起真实学生端 + 模拟教师端发图，用真实鼠标事件点缩略图，
> 覆盖 x64/x86 × 一次消息/常驻消息 四种组合）。

### 图片宽高是可选字段

`MSG_RICH_BEGIN` 的 `img_w` / `img_h` 只用于"开预览窗时先知道比例"。老教师端不发这两个
字段，解析出来是全 0，**不能当成错误**：`lms_img_draw_thumb()` 与 `lms_img_size()` 都会
退回到"解码 PNG 再取尺寸"。反过来，带长度异常（`> LMS_MAX_IMG_BYTES`）的图直接不画，
那是数据被破坏的信号。

> 配套文档：`docs/rich-message-design.md`（方案与选型）
> 本文只定义接口：请求/响应字段、参数含义、调用时机、与消息面板的数据交互。

先澄清一处用词：这个项目是原生 C/S 程序，没有 HTTP 后端。所谓"接口"分两层——

| 层 | 形态 | "请求" | "响应" |
|---|---|---|---|
| L1 | 进程内 C 函数（面板 ↔ 编辑模块） | 入参结构体 | 返回值 + 出参 |
| L2 | 进程内 C 函数（面板 ↔ 发送逻辑） | `lms_send_req_t` | `lms_send_resp_t` + 返回值 |
| L3 | TCP 帧（教师端 ↔ 学生端） | `MSG_RICH_*` 帧 | `MSG_RICH_ACK` 帧 |

## 0. 面板几何契约（460 宽）

面板加宽后，内部几何按下列规则计算，所有值都是"相对面板左上角"的逻辑像素，
乘 `S()` 后再落到设备像素（`lms_teachui.c: layout_att()` 已有这个惯例）。

| 项 | 值 | 说明 |
|---|---|---|
| 面板宽 `msgW` | 460 | `layout_att()` 里唯一来源 |
| 面板左 `msgX` | `W - 16 - msgW` | 右侧贴边 |
| 内边距 | 16 | 上下左右一致 |
| 内容宽 `cw` | `msgW - 32` = 428 | 所有子控件宽度基准 |
| 标题行 | — | **已取消**，正文标签直接占 `listTop + 44` |
| 正文标签 | 36 × 20 | 固定在 `cx`，与工具条同一行（工具条排在标签右侧） |
| 正文输入 | `cw` | 满宽 |
| 单选行 | 92 + 96 偏移 + 160 | 「一次消息」+「常驻消息（不拦人）」 |
| 按钮行 | `(cw - 16) / 3` 等分 | 发给选中 / 全体广播 / 撤回 |
| 状态行 | `cw` × 16 | 底部固定 |

最小窗口宽度从 960 提到 **1100**：面板多占 140，列表宽度维持原值 592，
否则 960 宽下列表只剩 452px，十列表头全部截断。

### 工具条预留槽

~~格式工具条插在「正文」标签与正文框之间~~ —— **实现时改为与「正文」标签同一行，
排在标签右侧**（垂直空间不够：正文区要留给正文和图片条）。实际几何：

```
labelY  = listTop + 44                   // 「正文」标签
toolbarY= listTop + 40                   // 工具条，与标签同行
tbX     = cx + 44                        // 标签右侧
bodyTop = listTop + 74                   // 正文顶
bodyH   = typeY - 10 - bodyTop - (图片条高 + 4)
```

工具条按钮 7 个（B/I/U/A+/A-/字色/•），每个 26×24、间距 4，合计 206，
从 `cx + 44` 排到 `cx + 250`，`cw=428` 有富余。

## 1. L1：编辑模块接口

模块：`src/lms_rich.h/.c` + `src/lms_rich_edit.c`（教师端）

### 1.1 打开 / 关闭

```c
typedef struct {
    HWND hRich;      /* [in] 正文编辑框，由面板创建（普通 EDIT 即可） */
    HWND hBar;       /* [in] 图片条容器，NULL 表示不支持图片 */
    HWND hToolbar;   /* [in] 格式工具条容器，NULL 表示无工具条 */
} lms_rich_edit_cfg_t;

int  lms_rich_edit_open(const lms_rich_edit_cfg_t* cfg, char* err, int errcap);
void lms_rich_edit_close(void);
```

| 返回值 | 含义 | 面板应做什么 |
|---|---|---|
| 0 | 成功，编辑框已换成 RichEdit | 正常流程 |
| -1 | `Msftedit.dll` 加载失败 | 置 `s_rich_ok=false`，保留原 EDIT，隐藏工具条，禁用图片粘贴，状态行提示一次 |
| -2 | 子类化或控件创建失败 | 同 -1 |
| -3 | 已初始化 | 幂等，视为成功 |

**调用时机**：`build_att()` 末尾（控件都建好之后）调用一次；`WM_DESTROY` 时
`lms_rich_edit_close()`。不要每帧调。

参数含义：
- `hRich`：必须已存在且是 `EDIT` 类。函数内部用 `SetWindowLongPtr` 换类不是正确做法——
  RichEdit 的窗口类在 `CreateWindowEx` 时就固定了，所以实现上是由本函数**销毁旧 EDIT、
  在原位置新建 `RICHEDIT50W`**，并把新 HWND 通过 `lms_rich_edit_hwnd()` 返回给面板。
  面板后续要用 `GetDlgItem` 之外的途径拿这个句柄，见 1.5。
- `hBar`：图片条由面板自绘或放子控件，编辑模块只负责往里塞缩略图和响应删除。
- `hToolbar`：可以传 NULL（P1 阶段没有工具条）。

### 1.2 导出（发送前调用）

```c
int lms_rich_edit_export(char** rtf, int* len, char* err, int errcap);
```

| 参数 | 方向 | 类型 | 含义 |
|---|---|---|---|
| `rtf` | out | `char**` | RTF 字节，`malloc` 分配，调用方 `free` |
| `len` | out | `int*` | 字节数（不含结尾 0） |
| `err` | out | `char*` | 失败原因，UTF-8，可直接显示 |
| `errcap` | in | `int` | `err` 容量，建议 256 |

| 返回 | 含义 | 面板动作 |
|---|---|---|
| 0 | 成功 | 继续组装 `lms_rich_msg_t` |
| -1 | 未初始化 | 内部错误，提示"富文本编辑器不可用" |
| -2 | 正文为空 | 提示"内容不能为空" |
| -3 | RTF 超过 192KB | 提示"内容过长，请精简" |
| -4 | `EM_STREAMOUT` 失败 | 提示"导出失败，请重试" |

**调用时机**：点击「发给选中 / 全体广播」后、调用 `lms_teacher_send_rich` 之前，
同步调用。典型耗时 <5ms（590 字）。

**副作用**：无。返回值里的 `rtf` 归调用方，编辑框内容不变。

### 1.3 重置 / 回填

```c
void lms_rich_edit_reset(void);              /* 清空正文 + 清空撤销栈 */
void lms_rich_edit_set_text(const char* u8); /* 纯文本回填，忽略格式 */
```

**调用时机**：
- `reset`：**现行实现不在发送成功后调用**（正文与图片保留，方便连发）。
  只在老师主动清空、或降级模式下切换编辑器时调用。
- `set_text`：只在降级模式（`s_rich_ok=false`）或草稿恢复时用。

### 1.4 图片条

```c
int                  lms_rich_img_count(void);
const lms_msg_img_t* lms_rich_img_at(int idx);
int                  lms_rich_img_add(const lms_msg_img_t* img, char* err, int errcap);
void                 lms_rich_img_remove(int idx);
void                 lms_rich_img_clear(void);
```

`lms_rich_img_add` 的响应：

| 返回 | 含义 | 提示文案 |
|---|---|---|
| 0 | 成功 | 状态行"已附加 N 张图片" |
| -1 | 已达 6 张上限 | "最多 6 张图片" |
| -2 | 单张超过 512KB | "图片太大，已压缩后仍超限" |
| -3 | 合计超过 2MB | "图片总大小超限，请删减" |
| -4 | 解码失败 | "这张图片无法识别" |

**调用时机**：三类入口统一走这里——`WM_PASTE`、`Ctrl+V`、`WM_DROPFILES`。
`lms_img_import_clipboard` 负责解码和缩放，`add` 只管入库和限额。

所有权：`add` 内部**深拷贝** PNG 字节。调用方拿到 `lms_msg_img_t` 后可以立即释放自己的
临时缓冲。这一点必须严格遵守，否则图片条和调用方会各 free 一次。

### 1.5 面板取新句柄

```c
HWND lms_rich_edit_hwnd(void);   /* 返回实际的 RICHEDIT50W 句柄；失败返回 NULL */
```

因为 1.1 会重建控件，`build_att()` 里原来的 `hBody` 会失效。面板在 `open` 之后
必须用这个函数刷新自己的引用（`s_hBody`），否则 `EM_SETLIMITTEXT`、`get_text_utf8`
都会打到已销毁的窗口上。

## 2. L2：发送接口

### 2.1 请求结构

```c
typedef struct {
    const unsigned char* png;
    int len, w, h;
} lms_msg_img_t;

typedef struct {
    const char*     rtf;       /* 已过滤的 RTF（ASCII） */
    int             rtf_len;
    int             img_n;     /* 0..6 */
    lms_msg_img_t   img[6];
} lms_rich_msg_t;

typedef struct {
    const char*           title;     /* [in] UTF-8；界面已取消标题，传 "" 即可 */
    const lms_rich_msg_t* rich;      /* [in] 富文本载荷；NULL 走纯文本 */
    const char*           plain;     /* [in] rich==NULL 时必填，UTF-8 */
    bool                  need_ack;  /* [in] 是否要求学生点确认才放行 */
    bool                  sticky;    /* [in] 常驻消息：不阻断、不确认 */
    const char**          ips;       /* [in] all=false 时的目标 IP 列表 */
    int                   n;         /* [in] ips 的元素数 */
    bool                  all;       /* [in] true=全体广播，ips/n 忽略 */
} lms_send_req_t;
```

字段语义：

| 字段 | 必填 | 取值范围 | 缺省/边界语义 |
|---|---|---|---|
| `title` | **否** | ≤30 字（UTF-8 ≤90 字节） | 2026-12-04 起界面不再有标题输入框，允许空串；字段仍随帧下发，老学生端照旧读 |
| `rich` | 二选一 | RTF ≤192KB，图 ≤6 张 | 为 NULL 时用 `plain` |
| `plain` | 二选一 | ≤1800 字节 UTF-8 | `rich` 非空时忽略 |
| `need_ack` | 是 | 0/1 | `sticky=true` 时强制忽略（常驻不要确认） |
| `sticky` | 是 | 0/1 | 常驻消息不占 `msg_active`，走独立记录 |
| `ips` | `all=false` 时必填 | 点分十进制，≤256 个 | 不在线的 IP 静默跳过 |
| `all` | 是 | 0/1 | true 时给所有在线目标 |

### 2.2 响应结构与错误码

```c
typedef struct {
    int  accepted;      /* 成功入队的目标数 */
    int  degraded;      /* 因客户端无 richmsg 能力改发纯文本的目标数 */
    int  rejected;      /* 因规格超限被跳过的目标数（目前恒 0，超限在发送前拦） */
    char reason[128];   /* rejected>0 时的首个原因，UTF-8 */
} lms_send_resp_t;

int lms_teacher_send_rich(const lms_send_req_t* req, lms_send_resp_t* resp);
```

| 返回 | 含义 | 面板动作 |
|---|---|---|
| ≥0 | 成功，值等于 `accepted` | 先 `refresh_msg_stat()`，再在**其后**追加 `degraded>0` 的提示（顺序反了会被刷掉）；**不 reset 编辑器** |
| -1 | 服务未启动（`t.th == NULL`） | "消息服务未启动" |
| -2 | 参数非法（rich 与 plain 都空 / all=false 且 ips 空；**title 空不算错**） | 提示具体原因 |
| -3 | RTF 超 192KB | "内容过长" |
| -4 | 图片规格不符（张数/单张/合计） | "图片超限" |
| -5 | 没有在线目标 | "没有可发送的机器" |

**调用时机**：`send_message(bool all)` 内部，参数组装完之后、状态刷新之前。

**关键约定：`lms_teacher_send_rich` 内部对 RTF 和图片做深拷贝。**
面板在函数返回后可以立即释放自己的 RTF / PNG 副本，不存在悬垂指针。
这条是接口契约的硬约束。（实现里发送成功后**故意不 reset** 编辑器，
那是交互选择，与所有权无关。）

### 2.3 调用时序

```
点击「全体广播」
  │
  ├─ ① lms_rich_edit_export(&rtf,&len,err)        失败 → MessageBox(err)，结束
  ├─ ② lms_rich_img_count() / at(i) → 填 req.rich
  ├─ ③ lms_teacher_send_rich(&req,&resp)
  │      ├─ 返回 <0 → 按错误码提示，编辑器内容保留（老师可改后重发）
  │      └─ 返回 ≥0
  │            ├─ ④ refresh_msg_stat()              ; 先刷新状态行
  │            ├─ ⑤ resp.degraded > 0 → 再写降级提示 ; 后写，否则被 ④ 覆盖
  │            └─ （不 reset：正文与图片保留，方便连发相近内容）
  └─ 结束
```

「发给选中」只差第一步取 IP 列表：`ListView_GetNextItem(LVNI_SELECTED)` 循环，
复用现有 `selected_ips()`（`lms_teachui.c:1151` 附近）。

## 3. L3：线协议

帧定义见 `docs/rich-message-design.md` 第 7 节。这里只补交互语义。

### 3.1 一次发送的完整往返

```
教师端                         学生端
  │ MSG_RICH_BEGIN ────────────→ │ 建组装上下文
  │ ←──────────── MSG_RICH_ACK(rtf,0,0)   请求第 0 块
  │ MSG_RICH_CHUNK(rtf,0,0) ───→ │ 落缓冲
  │ ←──────────── MSG_RICH_ACK(rtf,0,1)
  │ ...                          │
  │ MSG_RICH_CHUNK(img,1,0) ───→ │
  │ ←──────────── MSG_RICH_ACK(img,1,n)
  │ MSG_RICH_END ──────────────→ │ 校验 SHA → 投递 UI → 弹卡片
  │                              │
  │ ←──────────── MSG_ACK(id, …) │ 学生点确认（沿用现有帧）
```

### 3.2 ACK 语义

`MSG_RICH_ACK` 不只是"收到"，是**请求下一块**。教师端收到它才发下一块，
任何时刻每台在途 ≤1 块。收不到 ACK 的处理：

| 情况 | 教师端动作 |
|---|---|
| 3 秒未收到 ACK | 重发当前块，`try` +1 |
| `try` 达 2 次 | 该目标标失败，`MSG_RICH_ABORT` 通知学生端丢弃上下文 |
| 期间连接断开 | 标 `LOST`，重连后 `handle_hello` 从头补传 |

### 3.3 撤回的接口表现

撤回不走新接口，复用 `MSG_CLEAR(id, s, why=recall)`：

- 命中 `MSG_RICH_*` 组装中的上下文 → 丢弃缓冲，回 `revoked`；
- 命中已显示的卡片 → 关卡片 + 释放 `lms_rich_payload_t` + 关图片查看窗；
- 两种情况都回 `MSG_ACK(state=revoked)`，教师端状态行据此更新。

## 4. 数据交互与生命周期

### 4.1 所有权表

| 对象 | 创建者 | 持有者 | 释放者 | 释放时机 |
|---|---|---|---|---|
| 导出 RTF | `lms_rich_edit_export` | 面板 | 面板 | `send_rich` 返回后立即 |
| 图片条 PNG | `lms_rich_img_add`（深拷贝） | 图片条 | 图片条 | 删除单张 / `clear` / 关闭面板 |
| 发送记录副本 | `send_rich`（深拷贝） | `lms_teacher.c` 环形记录 | 环形淘汰 / LRU | 超过 8 条或内存超 24MB |
| 组装上下文 | `lms_agent.c` | agent 状态 | agent | `END`/`ABORT`/超时 30s |
| 学生端 payload | `lms_agent.c` | UI 线程 | UI 线程 | 卡片关闭 / 撤回 |

### 4.2 面板与编辑模块的交互

| 时刻 | 面板动作 | 编辑模块状态 |
|---|---|---|
| 页面创建 | `build_att()` → `lms_rich_edit_open()` | 就绪，正文空 |
| 用户输入 | 无（RichEdit 自己处理） | 内容变化，撤销栈累积 |
| 用户粘贴图片 | 子类化拦 `WM_PASTE`/`WM_DROPFILES` → `import` → `add` → `s_on_change()` | 图片条 +1，`PostMessage(WM_LMS_RICH_CHANGED)` 触发重排 |
| 点发送 | `export` → `send_rich` | 内容不变（未 reset） |
| 发送成功 | 只 `refresh_msg_stat()` + 降级提示 | **内容与图片都保留**，方便连发 |
| 发送失败 | 无动作 | 内容和图片都保留，老师可改后重发 |
| 页面销毁 | `lms_teachrich_reset()` 由模块自身在销毁时清 | 释放 RichEdit 与图片缓冲 |

关键：**发送成功也不 reset**。机房环境下老师连发几条相近内容是常态，
清空等于让他重敲一遍；撤回、重发都以这份内容为准。

### 4.3 状态行映射

| 场景 | `IDC_LMS_MSG_STAT` 文案 | 发送按钮 | 撤回按钮 |
|---|---|---|---|
| 未发送 | 未发送消息 | 可用 | 禁用 |
| 正在分块 | 正在发送…（n/N） | 禁用 | 禁用 |
| 已发出 | 已发 N 台 · 确认 a · 待 w · 可撤回 | 可用 | 可用 |
| 有降级 | 已发 N 台（M 台纯文本） | 可用 | 可用 |
| 撤回中 | 撤回中… 已回执 d/N | 可用 | 禁用 |
| 全部确认 | N 台已全部确认，卡片已关闭 | 可用 | 禁用 |
| 富文本不可用 | 纯文本模式（富文本组件不可用） | 可用 | 按原逻辑 |

### 4.4 实时校验的取舍

不在 `EN_CHANGE` 里导出 RTF 做体积校验——每敲一个字跑一次 `EM_STREAMOUT` 太重。
采用两级：

1. **输入时**：只限制纯文本字符数（沿用 `EM_SETLIMITTEXT 590`），给即时反馈；
2. **发送时**：导出后校验 `rtf_len ≤ 192KB`，超限返回 -3。

按 590 字估算，最坏情况 RTF ≈ 4KB，离 192KB 极远，实际不会触发。
上限存在的意义是防止未来放宽字数限制或粘贴超大内容时失控。

## 5. 降级路径的接口表现

| 降级场景 | `send_rich` 行为 | 面板可见结果 |
|---|---|---|
| 目标无 `richmsg` 能力 | 内部转纯文本下发，`resp.degraded` +1 | 状态行追加「M 台纯文本」 |
| `Msftedit.dll` 加载失败 | `rich` 恒为 NULL，只走 `plain` | 正文退回 EDIT，工具条隐藏，状态行提示 |
| RTF 过滤后为空 | 返回 -2 | 提示"内容不能为空" |
| 图片全部解码失败 | `img_n=0`，正文照发 | 状态行"图片处理失败，已忽略" |

## 6. 待定项（2026-12-04 已定）

| 项 | 现状 | 结论 |
|---|---|---|
| 工具条按钮集合 | B/I/U/字号/颜色/项目符号 + 清除格式，共 7 个 | 已按此落地，老师试用后再加 |
| 图片条位置 | 正文框下方 4px，有图才占高度 | 已落地；靠 `lms_teachrich_set_change_cb()` 触发重排 |
| RTF 上限 | `LMS_MAX_RTF = 192KB`（原写 256KB） | 按 590 字估算余量极大，实际不会触发 |
| 学生端卡片最大高度 | 工作区 62%（原设计 60%） | 已在投影与 1080p 实机截图确认 |
| 消息标题 | 已取消 | 学生端卡片本来不显示标题，白占高度 |
| 缩略图点击 | STATIC 需 `SS_NOTIFY` | 已修，见「图片区的命中测试」 |
