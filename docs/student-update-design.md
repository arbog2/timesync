# 学生端批量更新：设计说明

> 目标：教师机选一个学生端安装包，下发给指定或全部学生端，学生端自动完成更新，
> 教师端能看到每台的进度与结果。基于现有 C/S 协议扩展，不引入第三方库、不开新端口。

## 0. 现有约束（决定了方案形态）

| 约束 | 出处 | 影响 |
|---|---|---|
| 单帧上限 64KB | `lms_proto.h: LMS_MAX_FRAME` | 安装包必须分块 |
| 发送队列 >256KB 直接清空 | `lms_teacher.c: peer_enqueue()` | 不能一次性灌包，必须限流 |
| 协议是纯文本 `key=value` | `lms_proto.h` 头注释 | 二进制要 base64 |
| `lms_ui_msg_t.data` 只有 8KB | `lms_proto.h: LMS_MAX_UI_DATA` | 更新不能走 UI 消息通道 |
| 学生端 agent 单线程收发 | `lms_agent.c: agent_thread` | dispatch 里不能做重活，否则心跳超时 |
| 正在运行的 exe 不能删除/覆盖 | Windows 语义 | 替换必须借外部进程 |
| 服务是 SYSTEM，托盘是普通用户 | `service.c` / `trayguard.c` | 替换优先走服务 |
| `resource.rc` 的 FILEVERSION 写死 1,0,0,0 | `resource.rc:22` | **版本比较无从谈起，必须先做构建注入** |

## 1. 模块划分

| 文件 | 类型 | 职责 |
|---|---|---|
| `src/lms_update.h/.c` | 新增（教师端） | 包加载与校验、版本/架构解析、SHA-256、分发状态机、结果汇总 |
| `src/lms_update_agent.h/.c` | 新增（学生端） | 分块接收、落盘、校验、应用请求、状态回报 |
| `src/util.c` | 扩展 | `util_sha256_file()`（BCrypt，`auth.c` 已有同一套 API 用法） |
| `src/lms_proto.h` | 扩展 | `LMS_T_UPD_*`、`LMS_CAP_UPDATE`、`LMS_UPD_*` 状态枚举 |
| `src/lms_teacher.c` | 扩展 | HELLO 记录 build/arch/cap；处理 UPD_ACK/RESULT；200ms tick 里做超时重发 |
| `src/lms_agent.c` | 扩展 | HELLO 上报 build/arch/cap；处理 UPD_BEGIN/CHUNK/END/ABORT |
| `src/lms_teachui.c` | 扩展 | 「批量更新」面板：选包、选目标、进度表、结果行 |
| `src/service.c` | 扩展 | 轮询 `apply.req`、备份替换、重启托盘、回滚看门 |
| `src/main.c` | 扩展 | `--apply-update` 降级路径（服务未装时自举替换） |
| `src/resource.rc` + `build.bat` | 修改 | FILEVERSION 由构建参数注入（`/dVER=1,2,0,0` + `VER_STR`） |

**前置改动**：版本注入必须先做。否则所有学生端 `build` 都是 `1.0.0.0`，
「已是最新」会误判，更新永远发不下去。

## 2. 通信与下发机制

### 2.1 为什么不走 HTTP 或共享目录

- 共享目录依赖 SMB 与账号权限，机房常被组策略掐掉；
- 内嵌 HTTP 要新开端口、过防火墙、自己做鉴权；
- 现有 TCP 连接已经带 token 鉴权和在线状态，**复用最省事**。

代价是带宽利用率低（每块一个 RTT），内网 <1ms，5MB 包 / 16KB 块 = 320 轮，
80 台轮转约 1 分钟。够用。

### 2.2 传输：拉模式（stop-and-wait）

教师端**不主动推**，等学生端 ACK 再发下一块。每台任何时刻最多 1 块在途，
发送队列恒定 <32KB，天然绕开 `peer_enqueue` 的 256KB 清空逻辑，也不需要额外限速。

```
教师端 → 学生端
UPD_BEGIN
  id=<更新会话号>         每次「开始更新」递增，用于丢弃旧连接的残留块
  build=1.2.0.0
  arch=x64
  size=5242880
  chunk=16384
  total=320
  sha256=<64 hex>

UPD_CHUNK
  id=<会话号>
  seq=<0..total-1>
  data=<base64，16KB 原始数据 → 约 21.8KB，加头远低于 64KB 帧限>

UPD_END
  id=<会话号>

UPD_ABORT
  id=<会话号>
  reason=<教师端取消/换包>

学生端 → 教师端
UPD_ACK
  id=<会话号>
  seq=<刚写完的块号>       /* 收到即隐含请求下一块 */
  pct=<0-100>              /* 每 8 块回报一次，减少帧量 */

UPD_RESULT
  id=<会话号>
  state=rejected|ready|applied|failed
  reason=<架构不符|版本不满足|hash 不符|写盘失败|权限不足|启动失败>
  build=<应用后的版本>
```

### 2.3 学生端收包位置

在 `dispatch()` 里直接处理，**不 post 到 UI 线程**：
16KB base64 解码 + `fwrite` <1ms，不会拖垮心跳；post 到 UI 反而会因为
`lms_ui_msg_t.data[8192]` 装不下而丢数据。

写入 `%ProgramData%\LANTimeSync\update\timesync-<build>-<arch>.part`，
文件名带 build 和 arch，换包时自动作废旧文件。

### 2.4 断开与续传

- 学生端重连后在 HELLO 里带 `upd=<id>:<seq>`，教师端据此从 seq+1 续发；
- 教师端换包（id 变化）时，学生端丢弃不匹配的 `.part`；
- 整包失败：学生端删 `.part`，回 `UPD_RESULT(failed)`，教师端标红，可重发。

## 3. 版本校验与兼容性判断

### 3.1 包侧信息（教师端选包时解析一次）

| 项 | 来源 | 用途 |
|---|---|---|
| build | PE 的 `VS_FIXEDFILEINFO.dwFileVersion` | 版本比较 |
| arch | `IMAGE_NT_HEADERS.Machine`（0x8664 / 0x14C） | 架构匹配 |
| size / sha256 | 文件本身 | 完整性与进度 |
| product | `StringFileInfo/ProductName` | 防止误选 teacher.exe |

**四段整数比较**，不能比字符串（`"1.10" < "1.9"` 会翻车）。

### 3.2 学生端上报（HELLO 扩展）

```
build=1.0.0.0       自身 exe 的文件版本
arch=x64            自身进程架构（不是 OS 架构）
cap=msgrecall,update
```

### 3.3 下发前逐台过滤（教师端）

| 情况 | 处理 | 界面提示 |
|---|---|---|
| `arch` 与包不符 | 跳过 | 架构不符（x86 包推给 x64 机也一样跳过） |
| `build` == 包版本 | 跳过 | 已是最新 |
| `build` > 包版本 | 跳过 | 版本更高，不降级 |
| 无 `update` 能力位 | 跳过 | 客户端过旧，需手工装一次 |
| 在线但不在名单 | 允许（按 IP 匹配即可） | — |
| 离线 | 不计入本次 | 未下发（离线） |

### 3.4 学生端二次校验（防教师端判断过期）

收到 `UPD_BEGIN` 后自己再比一遍，任一不满足直接
`UPD_RESULT(state=rejected, reason=...)`，不落盘。
**不信任网络侧的任何结论**，这是唯一的防线——教师端可能是个旧版本、或者别人连上来冒充。

## 4. 下发范围选择

复用现有消息推送的交互，三个入口：

1. **选中学生**：`collect_selected()` 拿列表多选 IP，与 `send_message()` 完全一致；
2. **全体在线**：`all=true`；
3. **按班级**：用名单里的 `cls` 过滤（`lms_teacher_roster_snapshot()` 已有），
   适合「只更新 3 班」。

第一版**只做在线目标**：离线机器标「未下发」，等上线后老师再点一次。
不做自动补发——更新是重动作，不该在老师不知情时自动执行。

## 5. 应用、回滚与重试

### 5.1 为什么不能自己覆盖自己

`timesync.exe` 正在运行，Windows 不允许删除/覆盖其映像。
必须有一个外部进程在它退出后动手。

### 5.2 三级降级链

**路径 A（主）：服务替换**

机房部署必然装了服务（时钟同步 + 看门狗是主功能），服务是 SYSTEM，权限足够。

1. 学生端下载校验通过 → 写 `apply.req`（含 id/build/sha256/包路径）→ 回 `UPD_RESULT(ready)`
2. 服务每 5 秒扫 `%ProgramData%\LANTimeSync\`，发现 `apply.req`：
   - **重算 hash**（防止落盘后被替换）
   - `MoveFileExW(timesync.exe → timesync.exe.bak, REPLACE_EXISTING)`
     （运行中的 exe 允许改名，这是 Chrome 更新用的同一手法）
   - `MoveFileExW(new.exe → timesync.exe, REPLACE_EXISTING)`
   - 写 `apply.done`，调 `launch_tray_as_user()`（`trayguard.c` 现成函数）拉起新版本
3. 新进程在 `main()` 最早期写 `boot.ok`（含版本）
4. 服务在替换后 60 秒检查 `boot.ok`：
   - 有 → 清 `apply.req`，保留一代 `.bak`，完成
   - 无 → 还原 `.bak`，重启，写 `rollback.done`

**路径 B（降级）：托盘自举**

服务未装、且安装目录可写（绿色部署）：

1. 托盘把自身复制到 `%TEMP%\tsupd_<pid>.exe`
2. 用副本启动 `--apply-update <new> <target> --restart`，主进程退出
3. 副本等父进程句柄失效 → 替换 → 启动新 exe → 自删

**路径 C（兜底）：延迟到重启**

A、B 都失败（目录受保护且无服务）：
`MoveFileExW(..., MOVEFILE_DELAY_UNTIL_REBOOT)`，教师端标「待重启生效」。
机房不常重启，这条只保证不白下载。

### 5.3 回滚判据

只看**进程能否启动**，不看业务是否正常：
`boot.ok` 在 `main()` 入口、加载配置之前写，能写到就说明 exe 没坏。

网络不通、教师机没开，都不算更新失败，不回滚。

**防砖**：同一 sha256 连续回滚 2 次，写入 `update.blacklist`，之后拒绝该包。

### 5.4 重试

| 层级 | 策略 |
|---|---|
| 单块 | 5 秒无 ACK 重发，最多 3 次 |
| 整包 | 3 次失败 → 断开更新会话，标失败，`.part` 保留可续 |
| 连接断开 | 会话保持 30 秒（复用 `LMS_OFFLINE_MS`），重连按 seq 续传 |
| 应用失败 | 不自动重试，`UPD_RESULT(failed)` 上报，等老师决定 |

## 6. 进度反馈与结果上报

### 6.1 教师端每台状态

`lms_peer_t` 加：

```c
int  upd_state;      /* 0 空闲 1 排队 2 传输 3 已下载 4 已生效 5 失败 */
int  upd_pct;
char upd_info[64];   /* "传输 42%" / "已生效 1.2.0.0" / "失败：架构不符" */
```

UI 列表新增一列「更新」，与「配置」「守护」两列同一套路。

### 6.2 汇总行

`已下发 78 台 · 传输中 12 · 待生效 60 · 已生效 5 · 失败 1`

「已生效」不靠学生端回报：学生端重启后会重连，HELLO 里带新的 `build`，
教师端比对包版本即可确认。这比等一个可能丢的 RESULT 可靠。

### 6.3 学生端提示

复用 `lms_notify.c` 的卡片：下载中显示「正在更新，请勿关闭」，不阻塞操作；
应用前 3 秒倒计时（可设为 0 秒静默）。更新期间 `tray.quit` 标记抑制看门狗，
新进程启动时 `trayguard_clear_quit_mark()` 自动清掉，无需新机制。

## 7. 分期

| 期 | 内容 | 预估 |
|---|---|---|
| 一 | 版本注入、握手字段、分块下载、x64 在线目标、服务路径应用、进度与结果 | ~900 行 |
| 二 | 断点续传、按班级、回滚看门、托盘自举降级 | ~400 行 |
| 三 | 签名校验（WinVerifyTrust）、灰度（先 1 台验证再全班）、离线补发 | ~300 行 |

第一期就有完整可用链路，第二期补可靠性。

## 8. 未决问题

1. **构建版本号从哪来**：手改 `version.h` 还是 `build.bat` 参数？建议 `version.h`，
   跟源码一起走，避免每次敲命令。
2. **教师机架构 != 学生机架构**：x64 教师机要给 x86 机房发包，包必须按目标架构准备，
   界面上要能同时挂两个包（x64/x86），按目标机自动选。第一版可以只支持同架构。
3. **更新是否要老师二次确认**：下载完立刻应用会打断正在做题的学生。
   建议默认「下载后等老师点生效」，第二期做成可配置。
