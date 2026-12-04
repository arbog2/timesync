# 富文本消息 + 粘贴图片：设计说明

> 目标：教师端的「消息推送」支持加粗/斜体/下划线/字号/颜色/项目符号等基础排版，
> 支持 Ctrl+V 粘贴截图或拖入图片文件，学生端卡片按原样渲染。
> 沿用现有 C/S 协议扩展，不引入第三方库、不开新端口、不改鉴权。

## 0. 现有约束（决定了方案形态）

| 约束 | 出处 | 影响 |
|---|---|---|
| 单帧上限 64KB | `lms_proto.h: LMS_MAX_FRAME` | RTF 与图片都必须分块 |
| 发送队列 >256KB 直接清空 | `lms_teacher.c: peer_enqueue()` | 不能一次性灌，必须 stop-and-wait |
| 协议是纯文本 `key=value` + `\` 转义 | `lms_net.c: lms_msg_add()` | 二进制必须 base64 |
| `lms_ui_msg_t` 固定 8KB，靠 `PostMessage` 传结构体 | `lms_proto.h: LMS_MAX_UI_DATA` | 富文本不能塞进结构体，只能传堆指针 |
| 正文上限 `LMS_MAX_BODY=1800`，编辑框限 590 字 | `lms_proto.h:15`、`lms_teachui.c:3012` | 富文本必须走独立帧类型，不能挤 `MSG` |
| 学生端卡片正文是 `STATIC` 纯文本 | `lms_notify.c:363` | 渲染层要换控件 |
| 只支持 Win7 SP1+（x86/x64） | `README.md:330`、`app.manifest` | **排除 WebView2**（Win7 已停止支持） |
| 服务是 SYSTEM，卡片在托盘进程 | `service.c` / `trayguard.c` | 渲染只在托盘进程，不涉及服务 |
| 已有 SHA-256（BCrypt）与 base64 | `util.c`、`lms_net.c: lms_b64_encode()` | 校验与编码不用重写 |

## 1. 选型结论

**用系统自带 RichEdit（`Msftedit.dll` → `RICHEDIT50W`）做编辑与渲染，图片走独立附件区不分内嵌。**

| 方案 | 判定 | 理由 |
|---|---|---|
| WebView2 + HTML | ✗ | Win7 不支持；需外挂 Evergreen Runtime，机房离线部署不可行 |
| 自绘富文本引擎（GDI+ 逐 run 排版） | ✗ | 中英混排换行、标点避头尾、行高全要自己实现，500+ 行且排版粗糙 |
| 第三方富文本控件（Scintilla 等） | ✗ | 违反项目「零第三方库」约定，且不支持 RTF 图文 |
| **RichEdit 4.1 + RTF + 独立图片区** | **✓** | 系统自带、排版由系统保证、跨 Win7~Win11 一致；唯一代价是图片不能内嵌在文字流里 |

图片不内嵌是有意为之：卡片宽度只有 400px，正文里混排大图会挤成一条缝；
独立的缩略图区（每行 2 张、点击放大）在教室投影场景下更可读，也避开了
RichEdit 4.1 不支持 `EM_INSERTIMAGE`、只能靠 `\pict` 硬拼 RTF 的坑。

## 2. 整体架构

```
┌──────────────── 教师端 teacher.exe ────────────────┐
│  lms_teachui.c  消息面板                            │
│    ├─ 标题 EDIT                                     │
│    ├─ 正文 RICHEDIT50W（替换现 EDIT，803 行处）      │
│    ├─ 格式工具条（粗/斜/下划线/字号/颜色/项目符号）  │
│    └─ 图片条（自绘缩略图 + 删除）                    │
│         ↑ 粘贴/拖拽 → rich_paste.c                  │
│  lms_teacher.c  发送记录（内存，8 条环形）           │
│    └─ rich 分块状态机（stop-and-wait）               │
└──────────────────────┬─────────────────────────────┘
                       │ 现有 TCP :8900，帧=4B长度+文本
┌──────────────────────┴─────────────────────────────┐
│  lms_agent.c  学生端 agent（网络线程，单线程）        │
│    └─ MSG_RICH_* 组装 → 校验 SHA → 堆对象投递 UI     │
│  lms_notify.c 卡片（UI 线程）                        │
│    ├─ 标题 STATIC                                    │
│    ├─ 正文 RICHEDIT50W（只读、无边框、白底）         │
│    ├─ 图片区（GDI+ 自绘缩略图，点击弹原图窗口）      │
│    └─ 页脚 + 确认按钮                                │
└─────────────────────────────────────────────────────┘
```

新增文件：

| 文件 | 侧 | 职责 |
|---|---|---|
| `src/lms_rich.h/.c` | 共用 | RTF 危险组过滤、纯文本降级、CRC32、载荷分配释放 |
| `src/lms_img.h/.cpp` | 共用（编译两份） | GDI+ 初始化、剪贴板取图、DIB 翻转、缩放、PNG 编码/解码、缩略图绘制 |
| `src/lms_teachrich.h/.c` | 教师端 | RichEdit 正文、格式工具条、图片条、粘贴/拖拽拦截、RTF 导出 |
| ~~`src/lms_rich_edit.c`~~ | — | **未单独成文件**，职责已并入 `lms_teachrich.c`（见接口文档的命名对照表） |

改造点：

| 文件 | 改动 |
|---|---|
| `lms_proto.h` | 新增 `LMS_T_MSG_RICH_*`、`LMS_CAP_RICHMSG`、`LMS_MAX_MSG_IMG` |
| `lms_teacher.c/.h` | 发送记录加 rich 载荷；新增分块状态机与 tick 重传；撤回/补发走同一套 |
| `lms_agent.c` | 新增 `MSG_RICH_*` 分支；组装缓冲挂到 agent 状态 |
| `lms_notify.c` | 卡片正文换 RichEdit；新增图片区绘制与图片查看窗 |
| `lms_teachui.c` | 消息面板加宽到 460px；正文控件更换；工具条与图片条 |
| `build.bat` / `build_x86.bat` | `LIBS` 增加 `gdiplus.lib` |

## 3. 数据流

### 3.1 编辑与粘贴（教师端，纯本地）

```
老师 Ctrl+V
  → RichEdit 子类 WndProc 截获 WM_PASTE / WM_KEYDOWN(V) / 右键菜单
  → 剪贴板有 CF_DIB / CF_BITMAP / CF_HDROP(图片文件)?
      ├─ 是 → 不调默认粘贴，走 lms_img_import_clipboard()
      │        → 解码 → 等比缩到 ≤1920px → 编码 PNG → 入 m_images[]
      │        → 刷新图片条，状态行提示"已附加 1 张图片"
      └─ 否 → 放行默认粘贴（文字格式照常进 RichEdit）
```

粘贴图片**不进正文**，只进图片条；正文里由用户自己决定要不要写"见图"。

### 3.2 发送（教师端 → 学生端）

```
点「发给选中 / 全体广播」
  → 校验：RTF ≤192KB（`LMS_MAX_RTF`），图片 ≤6 张、单张 ≤512KB
  → EM_STREAMOUT(SF_RTF) 导出正文 RTF → lms_rich_sanitize() 白名单过滤
  → 生成 msg id（同现有 t.session + 自增 id）
  → 建发送记录 rec（RTF 副本 + 6 张 PNG 指针）
  → 逐目标判能力位：
      cap 含 richmsg → 走 MSG_RICH_BEGIN/CHUNK/END（stop-and-wait）
      否则           → RTF 转纯文本，截 1800 字节，走旧 MSG（图片丢弃）
  → 每块 16KB → base64 → 帧 <64KB；等 MSG_RICH_ACK 再发下一块
  → 3s 无 ACK 重传，2 次后该目标标失败；断线 → 标 LOST，重连补传
```

### 3.3 接收与渲染（学生端）

```
网络线程收到 MSG_RICH_BEGIN
  → 按 (session,id) 建组装上下文（malloc），记录 rtf_len / img_n / 各图尺寸
收到 MSG_RICH_CHUNK
  → base64 解码 → 追加到对应缓冲 → 回 MSG_RICH_ACK（请求下一块）
收到 MSG_RICH_END
  → 校验 SHA-256 与 rtf_len / img_len
  → 组 lms_rich_payload_t（堆）→ 挂到 lms_ui_msg_t.rich 指针
  → PostMessage(WM_LMS_NOTIFY) 投递，UI 线程负责 free
UI 线程
  → 卡片正文 RichEdit 灌 RTF（EM_STREAMIN，内存流回调）
  → 图片区逐张 GDI+ 解码 PNG → 等比缩放居中绘制
  → 点缩略图 → 弹出查看窗（可缩放、Esc 关）
```

### 3.4 撤回

沿用现有 `MSG_CLEAR`，不分富文本/纯文本：`(session,id)` 命中即关卡片。
关闭时释放 `lms_ui_msg_t.rich` 指向的 RTF 与 PNG 缓冲。

## 4. 内部存储模型

**全内存，不落盘。** 理由：撤回需要在教师端内存里保留原内容以支持断线补发；
学生端 UI 消息结构体放不下，但可以传堆指针；一次课 90 分钟，内存远没到需要落盘的量。

### 教师端

```c
/* lms_teacher.c 内 lms_msg_rec_t 扩展 */
char*                rtf;        /* UTF-8/ASCII RTF 副本，≤192KB */
int                  rtf_len;
int                  img_n;
lms_img_t            img[LMS_MAX_MSG_IMG];   /* {png*, len, w, h} */
```

预算：`LMS_MSG_RECORDS = 8` 条 × (192KB + 6×512KB) 上限约 26MB。

**实际淘汰策略是环形复用，不是 LRU**：`rec_new_locked()` 取
`t.msgs[t.msg_rec_next % LMS_MSG_RECORDS]`，复用槽位前先 `rec_free_rich(r)`
把上一条的 RTF 与全部 PNG 释放掉。所以第 9 条消息会直接顶掉最老那条的富文本载荷，
被顶掉的记录仍能撤回（id/state 还在），但已经补发不了图片。

### 学生端

组装上下文挂在 `lms_agent.c` 的 agent 状态上，最多同时 1 条（收到新 BEGIN 时
若旧上下文未完成，直接丢弃旧的并回 `MSG_RICH_ABORT`）。卡片关闭即 free。

## 5. 富文本格式

**传输格式 = RTF 子集（7-bit ASCII），由 `EM_STREAMOUT(SF_RTF)` 生成后白名单过滤。**

为什么不用自定义格式：教师端编辑框就是 RichEdit，用户直接改格式，
唯一能无损取出的就是 RTF；自己反推 `CHARFORMAT2` 再序列化等于重写一个排版模型。

### 允许保留的组

| 类别 | 组 |
|---|---|
| 字符 | `\b` `\i` `\ul` `\ulnone` `\strike` `\fs` `\cf` `\highlight` `\f`（字体表） |
| 段落 | `\ql` `\qr` `\qc` `\li` `\ri` `\fi` `\sb` `\sa` `\sl` |
| 列表 | `\pn` `\pnlvlblt` `\pnlvlbody` `\pntext` |
| Unicode | `\uN?` `\uc1` |
| 结构 | `\rtf1` `\ansi` `\deff` `\fonttbl` `\colortbl` `\pard` `\par` `\plain` |

### 必须剥掉的组

`\object` `\objdata` `\objclass` `\pict` `\field` `\fldinst` `\themedata`
`\datastore` `\rsidtbl` `\generator` `\info` `\*\` 开头的未知目标组。

剥离在教师端发送前和学生端加载前**各做一次**（教师端防误粘 OLE 对象，学生端防
教师端被篡改）。过滤器按组名匹配，遇到 `{` 深度 0 的未知控制字直接丢弃到配对 `}`。

### 体积

中文经 `EM_STREAMOUT` 后按 `\'hh` 编码，每字 6 字节（UTF-8 是 3 字节）。
590 字正文约 4KB RTF，2000 字约 13KB。上限 192KB 足够，超限在发送前拦下并提示
"内容过长，请精简格式后重发"。

代码页依赖（实测结论）：`SF_UNICODE` **并没有**让中文变成 `\uN?` 转义，它只影响
非 RTF 的纯文本输出。RTF 里中文仍是 `\'hh`，按头部 `\ansicpg936`（GBK）解释。
所以**两端必须是相同代码页的 Windows**——机房全是中文系统，成立；`lms_rich_to_plain()`
同样按 `CP_ACP` 解码。想彻底摆脱代码页得自己把 `\'hh` 重写成 `\uN?`，
属于二期项，当前不做。

## 6. 图片规格

| 项 | 值 | 理由 |
|---|---|---|
| 传输编码 | PNG | 无损、截图首选、体积可控；GDI+ 与 WIC 都能编解码 |
| 单张上限 | 512KB | base64 后 683KB，分 42 块，1 秒内传完 |
| 边长上限 | 1920px | 超过等比缩放，教室投影足够 |
| 张数上限 | 6 张 | 400px 卡片最多 3 行缩略图 |
| 合计上限 | 2MB | 80 台广播约 160MB 出流量，千兆内网约 2 秒 |
| 动图 | 只取首帧 | GDI+ 默认行为，粘贴时提示"动图按静态图发送" |
| 透明通道 | 保留 | PNG 自带 alpha；缩略图绘制时铺白底 |

来源处理：

| 剪贴板格式 | 处理 |
|---|---|
| `CF_DIB` / `CF_BITMAP` | `Gdiplus::Bitmap::FromHBITMAP` → 缩放 → PNG |
| `CF_HDROP` | 按扩展名过滤 png/jpg/jpeg/bmp/gif → `Image::FromFile` → 统一重编码 PNG |
| 文件拖入（`WM_DROPFILES`） | 同 `CF_HDROP` |

所有来源统一走"解码成位图 → 缩放 → 重编码 PNG"，避免各格式解码器差异，
也顺带剥掉 EXIF 和畸形文件风险。

## 7. 协议扩展

新增帧类型（老学生端不认识会走 `unknown type` 分支丢弃，不会误弹卡片）：

```
MSG_RICH_BEGIN
  id=<消息号>
  s=<教师端会话号>
  need_ack=0|1
  sticky=0|1
  rtf_len=<字节数>
  rtf_sha=<SHA-256 前 16 字节 hex>
  img_n=<0..6>
  img_len=<逗号分隔，如 102400,204800>
  img_w=<逗号分隔>      ; 可选，老教师端不发
  img_h=<逗号分隔>      ; 可选，老教师端不发
  total=<总块数>

MSG_RICH_CHUNK
  id=<消息号>
  s=<会话号>
  seg=rtf|img
  idx=<图片序号，seg=rtf 时为 0>
  seq=<块序号，从 0 起>
  data=<base64>

MSG_RICH_ACK          /* 学生端 → 教师端，拉模式 */
  id / s / seg / idx / seq     ; 已收下 seq，请求 seq+1

MSG_RICH_END
  id / s

MSG_RICH_ABORT        /* 任一侧都可发：教师端换消息，或学生端组装失败 */
  id / s / why
```

设计要点：

1. **stop-and-wait 而非窗口推送**。`peer_enqueue` 超 256KB 会清空队列，
   拉模式保证任何时刻每台在途 ≤1 块（约 22KB），天然绕开这个限制。
   与 `lms_update` 的 `UPD_ACK` 完全同构，可以直接复用那套超时重传骨架。
2. **一条消息一个 BEGIN/END**，id 与现有 `MSG` 共用命名空间，撤回不必区分类型。
3. **分块大小复用 `LMS_MAX_CHUNK`（16KB）**，base64 后 21.8KB，帧远低于 64KB。
4. **能力位 `richmsg`** 写入 HELLO 的 `cap` 字段，教师端据此分流。
5. **协议版本不升**（`LMS_PROTO_VER` 保持 1）：新增帧类型是可选的，
   不存在"版本不匹配就断连"的问题。
6. **`img_w` / `img_h` 是可选字段**。它们只用于"开预览窗前先知道比例"，
   缺失时学生端退回到解码 PNG 再取尺寸。所以接收端解析出全 0 **不是错误**，
   不能据此跳过绘制——`lms_img_draw_thumb()` 早期因为要求 `w/h > 0` 直接 return，
   症状是整排缩略图格子空白。

### 与现有撤回/补发的衔接

发送记录（`lms_msg_rec_t`）新增 `rich` 标记。断线补发时：

- `rich` 记录 → 重发 `MSG_RICH_BEGIN` 起头，走完整分块；
- 普通记录 → 现有 `MSG` 逻辑不变；
- 撤回仍按 `(session,id)` 发 `MSG_CLEAR`，命中即关卡片，无需改协议。

## 8. 接口设计

> 这里没有 HTTP 前后端：教师端与学生端都是同一个 C 工程编译的两个 exe，
> 所谓"接口"是进程内函数边界与线协议两层。

### 8.1 教师端对外（`lms_teacher.h`）

```c
#define LMS_MAX_MSG_IMG   6

typedef struct {
    const unsigned char* png;
    int len, w, h;
} lms_msg_img_t;

typedef struct {
    const char*     rtf;       /* 已过滤的 RTF，ASCII */
    int             rtf_len;
    int             img_n;
    lms_msg_img_t   img[LMS_MAX_MSG_IMG];
} lms_rich_msg_t;

/* 与 lms_teacher_send_msg 同参数，多一个 rich 载荷。
   rich 为 NULL 时退化为现有纯文本发送。
   返回实际入队人数；返回 -1 表示 RTF 超限或图片规格不符。 */
int lms_teacher_send_rich(const char** ips, int n, bool all,
                          const char* title, const lms_rich_msg_t* rich,
                          bool need_ack, bool sticky);
```

### 8.2 教师端 UI → 逻辑（`lms_teachui.c`）

```c
/* 发送按钮里组装载荷：从 RichEdit 导出 RTF + 从图片条取 PNG 指针 */
static bool build_rich_payload(lms_rich_msg_t* out, char* err, int errcap);

/* 富文本编辑器子类化：粘贴/拖拽拦截、工具条状态同步 */
bool lms_rich_edit_init(HWND hRich, HWND hImageBar);
void lms_rich_edit_free(void);
```

### 8.3 学生端（`lms_agent.c` / `lms_notify.c`）

```c
/* lms_agent.c：组装完成后挂到 UI 消息上，所有权转移给 UI 线程 */
typedef struct {
    char*                rtf;
    int                  rtf_len;
    int                  img_n;
    lms_msg_img_t        img[LMS_MAX_MSG_IMG];
} lms_rich_payload_t;

/* lms_proto.h 的 lms_ui_msg_t 增一个字段（不放数组，避免结构体膨胀） */
lms_rich_payload_t* rich;    /* 普通消息为 NULL */

/* lms_notify.c：与 show_message 并列的富文本卡片 */
static void show_rich(lms_ui_msg_t* m);
static void free_rich(lms_rich_payload_t* p);
```

### 8.4 共用（`lms_rich.h` / `lms_img.h`）

```c
/* lms_rich.h */
int  lms_rich_sanitize(const char* in, int in_len, char** out, int* out_len);
     /* 白名单过滤 + \'hh → \uN? 规整。返回 0 成功，out 由调用方 free。 */
int  lms_rich_to_plain(const char* rtf, int len, char* out, int cap);
     /* 降级用：取纯文本，按 UTF-8 字符边界截断 */

/* lms_img.h */
bool lms_img_init(void);
void lms_img_shutdown(void);
int  lms_img_import_clipboard(lms_msg_img_t* out, char* err, int errcap);
int  lms_img_import_file(const char* path, lms_msg_img_t* out, char* err, int errcap);
int  lms_img_encode_png(HBITMAP hbm, lms_msg_img_t* out);   /* 缩放+编码 */
void lms_img_free(lms_msg_img_t* img);
void lms_img_draw_thumb(HDC dc, const lms_msg_img_t* img, RECT rc);
```

## 9. 图片粘贴捕获（教师端）

RichEdit 默认不允许粘贴位图（未启用 `ECOLE_*` 时直接拒绝），所以必须自己接管：

| 入口 | 处理 |
|---|---|
| `WM_PASTE` | 子类 WndProc 里先判剪贴板，有图则拦截，不 `DefSubclassProc` |
| `Ctrl+V` | `WM_KEYDOWN` 判 `VK_V` + `GetKeyState(VK_CONTROL)`，同上 |
| 右键菜单「粘贴」 | 自己弹 `TrackPopupMenu`，菜单项「粘贴」走同一函数 |
| 拖文件 | `DragAcceptFiles` + `WM_DROPFILES` |
| `Ctrl+Shift+V` | 强制纯文本粘贴（清格式），给需要干净文本的场景留后门 |

判定顺序不能反：先判图片再判文本。剪贴板里同时有 `CF_DIB` 和 `CF_UNICODETEXT`
是常态（从 Word 里复制一段带图内容），此时优先按图片处理会丢掉文字。
正确做法：`CF_HDROP` 且全是图片 → 只处理图片；否则若有纯文本 → 走默认粘贴；
纯文本为空且有 `CF_DIB` → 才按图片处理。这个顺序要在实现时写死。

导入后不阻塞 UI：解码 + 缩放在 100ms 量级（1920px PNG），可直接同步做；
若超过 300ms（超大位图），改用一次性工作线程并在图片条位置显示"处理中"。

## 10. 渲染与布局

### 卡片尺寸

现有 `MSG_CARD_W=400`、`MSG_CARD_H=224`（`lms_notify.c:26`）固定。
富文本卡片改为：

```
宽度：固定 440
高度：14（顶留白）+ 正文高 + 8 + 图片区 + 44（页脚）
      总高 ≤ 工作区 × 62%（card_max_h()）
      正文最多 = card_max_h() - 14 - 44 - (图片区 + 8)，下限 72
正文：RichEdit 高度 = 总高 - 其他；超出时 RichEdit 内部滚动（WS_VSCROLL）
图片：每行 3 张，缩略图 88×64，间距 6，行高 70
```

常驻卡片仍然贴右下角，一次消息卡片按现有 `msg_card_top()` 逻辑往上让位。

**没有标题行**。设计阶段留了 48px 标题，实现时取消了：学生端卡片本来就只显示
正文与页脚，标题行等于白占高度。`title` 字段仍留在帧里给老客户端读，界面不再填。

图片区高度由张数算出（`rich_img_height()`）：`rows * (IMG_TH_H + IMG_GAP) + IMG_GAP`，
0 张时为 0，卡片不高出空白。

### RichEdit 作为展示控件的适配

| 问题 | 处理 |
|---|---|
| 白底与卡片背景不一致 | `EM_SETBKGNDCOLOR(0, RGB(255,255,255))` |
| 有 3D 边框 | 创建时不加 `WS_EX_CLIENTEDGE`，需要边框就自绘 |
| 可选中/可编辑 | `EM_SETREADONLY(TRUE)`；`EM_SETOPTIONS` 去掉 `ECOLE_*` 与 `ES_SAVESEL` |
| 光标闪烁 | 只读 + `WS_EX_NOACTIVATE` 时不抢焦点即可 |
| 有默认撤销栈 | `EM_SETUNDOLIMIT(0)`，省内存 |
| 兼容模式下换行不对 | `EM_SETTARGETDEVICE(h, NULL)` 关闭打印机度量 |
| 滚动条难看 | 需要时 `WS_VSCROLL` + 自绘滚动条（二期），一期用系统滚动条 |

### 图片查看窗

点缩略图 → 独立 `WS_POPUP` 置顶窗（`WS_EX_TOPMOST | WS_EX_TOOLWINDOW`），
窗口类 `LMSImgView`，按工作区 **82% × 78%** 等比缩放，小图最多放大 3 倍
（再大全是马赛克），最小 380×260。深色底 + 48px 底栏 + 「关  闭」按钮，
`Esc` / 回车 / 空格 / 按钮 / `WM_CLOSE` 都能退。

打开预览时若当前卡片是"一次消息"且不需要确认，会**停掉自动收起定时器**并发一个
10 秒的宽限：学生正在看图时卡片突然消失会很突兀。

**点击必须真的到达图片区**。图片区是 `STATIC` 子窗口 + `SetWindowSubclass`，
样式漏了 `SS_NOTIFY` 时 STATIC 对 `WM_NCHITTEST` 返回 `HTTRANSPARENT`，点击会
穿透给卡片父窗口，`ImgBarProc` 收不到 `WM_LBUTTONDOWN`，表现为「点缩略图没反应」。
所以：创建时带 `SS_NOTIFY`、`ImgBarProc` 里 `WM_NCHITTEST` 返回 `HTCLIENT`、
`MsgCardProc` 再用 `card_img_click()` 兜一次，三处叠加。

## 11. 兼容与降级

### 版本矩阵

| 教师端 | 学生端 | 行为 |
|---|---|---|
| 新 | 新（cap 含 `richmsg`） | 完整富文本 + 图片 |
| 新 | 旧（无 `richmsg`） | 自动降级：RTF→纯文本，截 1800 字节，丢图片；UI 提示"N 台客户端过旧，已改发纯文本" |
| 旧 | 新 | 新学生端继续支持 `MSG`/`MSG_PIN`，行为完全不变 |
| 新 | 更旧（<1.0.x，无 `cap` 字段） | 同"旧"，按无能力位处理 |

混合目标（一部分支持、一部分不支持）时，**同一条消息分成两批发，共用同一个
`(session,id)`**：学生端按 id 去重，撤回按 id 生效，两批都能撤。代价是教师端的
"已确认 N/M"要按两批合并统计——`lms_teacher_last_msg()` 里目标状态已经按 `ip[]`
快照统计，天然支持。

### 降级链

```
RichEdit 加载失败（Msftedit.dll 缺失）
  → 全局置 s_rich_ok=false
  → 教师端正文退回多行 EDIT，隐藏工具条，粘贴图片禁用并提示
  → 学生端卡片退回 STATIC 纯文本 + 图片区仍显示
  → 日志 LOG_WARN 一次，不重复刷屏
```

Win7 自带 `Msftedit.dll`（Vista 起就在系统目录），缺失概率极低，
但加载失败必须静默降级，不能弹框——机房 80 台同时弹框是灾难。

### 其他降级点

| 场景 | 处理 |
|---|---|
| RTF 校验失败 / SHA 不符 | 该消息标记失败，回执 `MSG_RICH_ABORT`，UI 不弹卡片；教师端标"投递失败" |
| 图片解码失败（单张） | 该张画占位块「图片无法显示」，其余照常 |
| RTF 长度超限（>192KB） | 教师端发送前拦下，提示精简 |
| 图片超限 | 教师端粘贴时拦下，提示压缩或减少张数 |
| 组装超时（30s 未收齐） | 学生端丢弃上下文并回 `ABORT`；教师端标失败 |
| 学生端内存不足 | 丢弃整条消息并回 `ABORT`，不影响其他消息 |

### 安全

1. 学生端 RichEdit 一律只读 + 禁用 OLE 对象，RTF 白名单二次过滤，
   防止教师端误粘 OLE/字段/嵌入对象导致学生端加载 ActiveX。
2. 图片只走 PNG 重编码路径，不直接透传原始字节，剥掉 EXIF 与畸形文件风险。
3. 单条消息总字节数在 `MSG_RICH_BEGIN` 里声明，学生端先校验上限再分配缓冲，
   防止伪造的 `rtf_len` 触发超大 `malloc`。

## 12. 依赖清单

**第三方依赖：零。** 全部系统组件，Win7 SP1 起自带。

| 组件 | 用途 | 引入方式 |
|---|---|---|
| `Msftedit.dll`（`RICHEDIT50W`） | 富文本编辑与渲染 | `LoadLibraryW` + `CreateWindowExW` |
| GDI+（`gdiplus.dll`） | PNG 编解码、缩放、绘制 | `gdiplus.lib` + `GdiplusStartup` |
| BCrypt（`bcrypt.dll`） | SHA-256 | 已在 `build.bat` 的 `LIBS` 里 |
| base64 | 分块编码 | 已有 `lms_b64_encode/decode` |

需改动的构建配置：

- `build.bat` 与 `build_x86.bat` 的 `LIBS` 加 `gdiplus.lib`；
- **GDI+ 的头文件只提供 C++ 接口**（`gdiplus.h` 里是 `namespace Gdiplus`），
  所以图片模块必须单独用 C++ 编译：文件后缀用 `.cpp`，构建脚本里按扩展名走 C++ 编译器。
  C++ 侧统一用 `Gdiplus::DllExports::` 里的扁平 API（`Gdip*`），不碰 C++ 包装类；
- `util.h` 加 `extern "C"` 包裹，否则 C++ 侧调 `util_logf` 链接不到 C 实现的符号；
- 不需要改 `app.manifest`（comctl32 v6 已声明，RichEdit 不依赖它）。

不选 WIC 的原因：GDI+ 一套 API 同时覆盖"位图 ↔ PNG"和"缩放 + 绘制"，
再加 WIC 是重复引入；WIC 的优势（HEIF/AVIF 等新格式）在这个场景用不上。

## 13. 分阶段落地

| 阶段 | 内容 | 可独立验证 |
|---|---|---|
| P1 | 协议扩展 + 教师端 RichEdit 编辑器 + 纯文本降级 + 学生端 RichEdit 渲染（无图片） | 两端都能收发加粗/变色文本 |
| P2 | 图片粘贴、缩放、PNG 编码、图片区渲染、查看窗 | Ctrl+V 截图 → 学生端看到缩略图 |
| P3 | 撤回/补发对接、断线重传、混合能力分流、超限拦截 | 断网重连后富文本自动补发 |
| P4 | 工具条打磨、自绘滚动条、多图排版优化 | 纯体验 |

P1 就可以先合入，图片能力作为独立增量，避免一次性改动过大。

## 14. 测试要点

| 用例 | 预期 |
|---|---|
| 粘贴 1920×1080 截图 | 编码后 <512KB，学生端清晰可读 |
| 粘贴 8000×6000 大图 | 缩到 1920 长边，不超时 |
| 从 Word 复制带图带文字的段落 | 只粘文字格式，图片单独进图片条（按第 9 节判定顺序） |
| 6 张图 + 2000 字 | 总块数约 200，单台传输 <3s |
| 发给 3 台新 + 2 台旧 | 新的收富文本，旧的收纯文本，撤回两边都生效 |
| 传输中断线 | 重连后从头补传，不产生半张卡片 |
| 撤回富文本消息 | 卡片立即关闭，图片查看窗一并关闭 |
| 常驻富文本消息 | 一直挂着，重启学生端后恢复 |
| x86 + x64 混编 | 两端都能正常收发（PNG/RTF 无架构差异） |
| Win7 实机 | 不依赖 WebView2，RichEdit 正常渲染 |
| 点缩略图 | 弹出置顶大图窗，尺寸随图片比例；点空白处不弹 |
| 点第 2 / 3 / N 张缩略图 | 打开的是对应那张，不是第一张 |
| 双击缩略图 | 与单击行为一致，不会开两个窗 |
| 关图后卡片仍可确认 / 自动收起 | 停掉的定时器在关闭预览后重新武装 |
| 教师端不发 `img_w`/`img_h` | 学生端仍能画出缩略图与预览窗（解码补尺寸） |

自动化回归：`tools/e2e_img_preview.py`（真实 `timesync.exe` + 模拟教师端，
真实鼠标事件点缩略图，覆盖 x64/x86 × 一次消息/常驻消息），
`tools/lms_e2e.py`（既有链路：消息确认、配置下发、签到、撤回）。
