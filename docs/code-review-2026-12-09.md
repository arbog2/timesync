# LANTimeSync 代码审查报告（2026-12-09）

审查范围：`src/` 全部 C/C++ 源码（约 2.7 万行，学生端 `timesync.exe` + 教师端 `teacher.exe` 双程序）、`build.bat` / `build_x86.bat` / `build_all.bat`、`README.md`、`tools/` 测试脚本。

方法：逐模块精读（协议、更新、守护、配置、校时、名单解析、界面抽查）+ 全库危险模式扫描（无界字符串、内存拷贝、线程/进程启动、时间比较、编码转换点）。

局限：本机无 MSVC 工具链，未能试编译取 `/W3` 级别下的真实警告全集；`lms_teachui.c`（5410 行）、`lms_teacher.c`（3723 行）、`netguard.c` 后半段为抽查，未逐行审完。建议后续按模块分轮深审。

结论先行：校时核心（`task.c`/`ntp.c`）和名单解析（zip/inflate/xlsx/SQLite 参数绑定）写得相当扎实；**主要风险集中在机房管理链路的身份与权限边界上**——更新分发无签名、进程守护有提权回退、ProgramData 目录对学生可写使多项保护可被绕过。另有 1 处确凿崩溃 bug（图片二次缩放使用已释放位图）。

分级说明：严重 = 同网段可达的提权/RCE；高 = 保护机制可被学生绕过或功能确凿损坏；中 = 特定条件下可用性/数据正确性问题；低 = 风格、边际隐患与工程改进。

---

## 严重

### S1 批量更新无签名 + token 明文传输：伪造教师端 = 学生机 SYSTEM 级远程代码执行

- 证据：
  - 学生端下载校验只比对**帧内携带的** sha256（`lms_agent.c:869` `_stricmp(sha, s_upd.sha256)`，`s_upd.sha256` 来自 `UPD_BEGIN` 帧，:754），无任何签名/公钥校验，伪造发送方可同时提供包体与期望哈希，校验必然通过。
  - `UPD_APPLY` 后学生端复制自身为 updater 副本并替换 `timesync.exe` 本体（`lms_agent.c:882`、`main.c:227 apply_update`）；该 exe 同时是 Windows 服务本体，下次启动以 SYSTEM 运行。
  - 教师端 token 校验为明文 `strcmp`（`lms_teacher.c:441`），且配置留空时完全不校验（:441 条件、`config.c:165` 默认空）；TCP 帧明文发送 token（`lms_agent.c:1341`），同网段嗅探即可获得。
  - 学生端对教师的确认仅为收到任意 `HELLO_OK` 文本（`lms_agent.c:1165`），无挑战应答。
- 触发：同网段任意主机冒充教师端即可向学生机推送任意“timesync.exe”，点“生效”或等待下次开机即以 SYSTEM 执行。**最可能的攻击者就是学生机本身。**
- 注：README 已声明“不加密、token 只防误连”，但“防误连”与“推任意 exe 并以 SYSTEM 执行”之间的落差未在文档中明示。
- 建议：
  1. 更新包加数字签名：教师端用私钥对包签名，学生端内置公钥验签（Authenticode 或自选 Ed25519 小实现）。验签失败整包拒绝。
  2. token 改 HMAC 挑战应答（HELLO 时双向各出随机数，互算 HMAC 后再放行），至少防嗅探重放。
  3. token 为空时禁用更新下发与关机/重启指令（保留消息类低危功能），并在教师端状态栏常驻告警（现仅启动时日志/事件提示一次）。

---

## 高

### H1 `lms_guard` 拉起保活程序失败时回退到当前令牌（服务 = SYSTEM)，与注释声称的降权矛盾

- 证据：`lms_guard.c:196-223`。`pick_user_token()` 失败（无人登录）或 `CreateProcessAsUser` 失败时，最终走 `CreateProcessW`（:216），服务模式下即以 SYSTEM 执行 keep 条目。注释（:163-170）宣称“降权后最坏也只是以他自己的权限跑一个程序，不存在提权”，实现与注释矛盾。
- 触发：学生改 `[guard] keep` 为恶意程序，再注销/锁屏使取用户令牌失败（无交互会话时 `WTSQueryUserToken` 失败，且 `CreateRestrictedToken` 也可能失败）→ 服务以 SYSTEM 执行该程序。
- 建议：删除回退分支，取不到降权令牌就本轮放弃并记 WARN。宁可保活失效，不可 SYSTEM 执行不可信路径。

### H2 ProgramData 目录对 BUILTIN\Users 可写，auth.dat / checkin.state / tray.quit / 更新 .part 均可被学生删改

- 证据：`util.c:174` SDDL 含 `(A;OICI;GRGWGX;;;BU)`，目录及子文件对所有登录用户可读写。敏感文件全在此目录：
  - `auth.dat`（`auth.c:18`）：删之即免密码（`auth_is_set` 返回 false 后 `auth_prompt_verify` 直接放行，`auth.c:247`）。
  - `checkin.state`（`lms_agent.c:331`）：删之即在重启后逃掉签到锁屏恢复。
  - `tray.quit`（`trayguard.c:37`）：学生可写入让服务看门狗罢工，再杀托盘进程即可长期逃逸 GUI。
  - 更新 `.part`（`lms_agent.c:713 upd_dir`）：下载校验通过（READY）后文件仍在该目录；`upd_on_apply`（:882）只查 `ready` 标志，**生效前不重验 sha256**。学生在 READY 后替换 `.part` 内容即可让“生效”装入自己准备的 exe（下次开机 SYSTEM 执行，见 S1）。
- 建议：
  1. `upd_on_apply` 生效前重新计算 sha256 并与登记值比对（成本一次文件读取）。
  2. 敏感状态文件单独收紧 ACL（如 `auth.dat`、`checkin.state` 只允许 SYSTEM/Administrators 写、Users 读），或移至只有服务可写的位置；至少 `auth.dat` 不应与日志同等放开。
  3. `tray.quit` 已有时间戳内容，服务侧应校验时间戳新鲜度并记录，写得过旧自动失效（现逻辑只看存在性，`trayguard.c:197`）。

### H3 `lms_img.cpp` 图片超限二次缩放使用已释放位图（确凿崩溃 bug）

- 证据：`lms_img.cpp:169-182`。`encode_png(fit)` 后 :170 已 `GdipDisposeImage(fit)`，但二次缩放分支 :182 仍以 `fit` 为源 `GdipDrawImageRectI`。即图片编码后 >512KB 且边长 ≥134px（0.6 缩放后 ≥80）时必触发：使用已释放 GDI+ 对象，轻则画错/编码失败，重则堆损坏崩溃。
- 触发：教师在富文本消息中粘贴/拖入尺寸稍大但仍属正常范围的图片（如手机截图直接粘贴）。
- 建议：二次缩放改用第一次编码的 `tmp` PNG 重新解码为位图作为源，或调整流程为“先缩放、再编码、仍超限则递归缩放”。并补一个 >512KB 编码结果的测试图片到 `tools/fixtures`。

### H4 README 宣称教师端最多 511 台，与代码上限 256 及 FD_SETSIZE 关系矛盾

- 证据：`README.md:177`“最多带 511 台（FD_SETSIZE=512）”；而 `lms_proto.h:12` `LMS_MAX_PEERS 256`，`peer_alloc` 满后新连接直接关闭（`lms_teacher.c:1165`，仅日志 WARN）。300 台以上机房会出现约一半学生机连不上且教师界面无明显告警。
- 附带风险：`FD_SET` 的安全性目前靠“256+2 < 512”的数量巧合；若有人按 README 把 PEERS 调到 500+，当进程 socket 句柄值超过 512 时 `FD_SET` 会写穿 `fd_set` 栈缓冲（`lms_teacher.c:1291`、`lms_agent.c:1413`、`ntp.c:113` 同型）。Windows 的 SOCKET 值并不保证小于 FD_SETSIZE。
- 建议：统一上限：或把 `LMS_MAX_PEERS` 提到与 FD_SETSIZE 匹配并在 `peer_alloc`/主循环里显式校验 `s < FD_SETSIZE`，或修正 README 为 256；同时给未发 HELLO 的连接更短超时（如 10 秒，现有 30 秒离线线对从未鉴权的连接占槽过久）。

---

## 中

### M1 富文本分块接收无序号防重、无完整性校验，补发/重发会错位拼接且静默显示坏内容

- 证据：`lms_agent.c:1049 rich_on_chunk` 只校验 seq 范围与 seg/idx，不维护期望序号。教师端超时重发上一块时，学生端会把重复数据写入当前位置并继续推进，最终长度仍“对得上”（`rich_on_end:1090` 只比总长）。对照之下更新分块有 `seq == next` 校验（:825）。
- 另：`lms_rich_crc`（`lms_rich.c:20`）定义后无人调用（死代码），rich 协议帧（`lms_proto.h:57-58`）也不带 CRC，TCP 之外没有任何组装完整性检测。
- 建议：`rich_on_chunk` 增加 expected seq：重复块直接回 ACK 不落数据；乱序块回请求期望块。或帧尾加 CRC32 并整条校验（工具现成）。闲置的 `lms_rich_crc` 二选一接入或删除。

### M2 长度/数值累积无饱和，多处有符号溢出 UB

- `lms_agent.c:992 rich_parse_lens`：`v = v*10 + 数字` 无上限，“9999999999” 即溢出 int（UB），后被 `> LMS_MAX_IMG_BYTES` 判断可能因回绕成负数绕过。
- `lms_xlsx.c:460 parse_ref`：`c = c*26+...`、`r = r*10+...` 同类（ref 缓冲 24 字节，恶意 xlsx 可触发）。
- `lms_rich.c:154 \uNNNN`：digits 无上限，`v*10` 溢出；且 >0xFFFF 不做代理对（emoji 显示方块，功能缺口）。
- 触发面均为网络帧（教师端）或教师导入的 xlsx 文件，现实概率低，但都是加几行钳制即可消除的 UB。
- 建议：统一改 `strtol` + 钳制到合理区间。

### M3 学生端 RTF 未过滤，sanitize 只有教师端一侧

- `lms_rich_sanitize` 仅在 `lms_teachui.c:2803` 发送前调用；学生端 `rich_load_rtf`（`lms_notify.c:270`）直接把收到的 RTF 喂给 RichEdit。伪造/被劫持的教师帧可送 `\pict`、`\object`、`\shppict` 等到达学生端 RichEdit 解析器（RichEdit 未开 ECOOBJECT，OLE 实例化风险有限，但解析器自身攻击面敞开）。
- 建议：学生端组装完成后、STREAMIN 前同样走一遍 `lms_rich_sanitize`（纵深防御，成本一层 memcpy）。

### M4 学生端更新接收未设包大小上限

- `lms_agent.c:761` 只查 `size > 0`；教师端自限 64MB（`lms_teacher.c:2177`），但学生端对声明大小与实际写入无上限。伪造/故障的发送方可声明巨量 size 并持续发块，直到写满学生机磁盘。
- 建议：学生端钳制 `size ≤ 128MB`，且 `total` 与 `ceil(size/chunk)` 一致、`written` 超 size 立即终止。

### M5 发送队列 256KB 静默整清

- `lms_teacher.c:288-290`：`out.len > 256KB` 时 `lms_buf_clear` 丢弃**包括刚入队帧在内的全部**待发数据，无日志计数、无断开信号。弱网下消息可能无声丢失（靠重连补发兜底，但补发只覆盖未撤回的常驻/最近消息）。
- 建议：超阈值直接 `peer_close` 触发学生端重连走补发路径，并记一条 WARN。

### M6 HELLO 解析在锁外写 peer 字段，与 UI 快照读竞态

- `lms_teacher.c:453-471` 在未持 `t.cs` 时写 `p->host/user/ips/caps/build/arch/mac/boot`，UI 线程持锁快照读这些字段（`lms_teacher_snapshot`），可能读到撕裂的 UTF-8。`t.ver++`（:650）也在锁外。与文件自述的“统一状态锁”约定不符。
- 建议：HELLO 先解析到栈变量，`EnterCriticalSection` 后一次性发布。

### M7 服务失败恢复动作只执行 3 次，之后被杀不再自愈

- `service.c:158-168` 配置了 3 条重启动作（5s/15s/30s）后 SCM 不再拉起。学生 24 小时窗口内连杀服务 4 次即永久生效；GUI 侧看门狗（`window.c:965`）多半非提权，`StartService` 报 ACCESS_DENIED 静默跳过，最终服务躺平而界面只显示“已停止”。
- 建议：恢复动作序列加长（SCM 允许至多 3 条动作，但可把第 3 条延迟拉大并配合计划任务定期自愈），或在 GUI 在“已安装已停止”持续存在时给出明确告警文案。

### M8 托盘看门狗按 exe 名判活，可被同名假进程欺骗

- `trayguard.c:97` 只看进程名 `timesync.exe` 是否存在。学生在机器上放一个同名空转进程（甚至改名自己的程序），看门狗即认为真托盘在跑、永不拉回。
- 建议：判据升级为单实例互斥体 `Local\LANTimeSync` 存在性，或主窗口类存在性。

### M9 配置保存失败的回退路径会删除原配置

- `config_extra.c:102-108`：`MoveFileEx(REPLACE_EXISTING)` 失败后先 `DeleteFileA(path)` 再移动，移动再失败则原配置丢失（只剩 .tmp）。同卷替换本极少失败，故定中低；但“原子写”的承诺在此被打破。
- 建议：失败时保留原文件并向 UI 报错，不要删除。

### M10 `util_single_instance` 未清零 last-error

- `util.c:226-233`：`CreateMutex` 成功后靠 `GetLastError()==ERROR_ALREADY_EXISTS` 判断，调用前未 `SetLastError(0)`。若此前 API 残留该错误码，会把刚创建成功的互斥体误关，导致单实例失效（罕见但确凿的错误写法）。
- 建议：创建前 `SetLastError(0)`。

### M11 `lms_agent_stop` 超时后仍释放连接资源，与连接线程竞态

- `lms_agent.c:1504-1517`：等待 5 秒超时后仍关 socket 并 `lms_buf_free`。若线程正卡在 `lms_connect` 的 3 秒 select 或长处理里，之后会使用已释放的 buf/socket。
- 建议：超时后只置 detach 不释放，或分段等待并确认线程真正退出再释放。

### M12 学生端图片绘制未钳制解码后像素尺寸

- `lms_img.cpp:395` 只查 PNG 字节数 ≤512KB，未查解码像素。恶意 PNG 头部声明超大尺寸时 GDI+ 解码可能尝试巨额分配。小图变大图（decompression bomb）面在教师帧侧。
- 建议：解码前读 PNG IHDR 宽高（或用 GDI+ 取尺寸后先校验面积上限，如边 ≤1920）再真正解码绘制。

### M13 GUI 每秒在 UI 线程查询 SCM 状态

- `window.c:975 refresh_service_status` 由 1 秒定时器驱动，在 UI 线程做 `OpenSCManager/OpenService/QueryServiceStatus`。SCM 繁忙时界面会卡顿（启停动作已放工作线程，查询没有）。
- 建议：查询放工作线程，结果 PostMessage 回 UI。

### M14 配置守卫（cguard）的定位容易误解为安全机制

- `cguard.c` 宽限期逻辑本身设计得不错，但它防的是“环回地址/不可用配置”，**防不了改到攻击者控制的非环回 NTP 服务器**：攻击者服务器能正常应答时，3 分钟后新配置被接受并经 `write_lastgood(live)`（:359）固化为基线。README“防篡改”表述偏强。
- 背景矛盾：若配置目录为学生只读（Program Files 部署），cguard 写 lastgood 也会失败，此时保护全靠 ACL 本身；若目录可写，学生可同时改 config 与 lastgood。
- 建议：文档与界面改称“防误改/防自断网”，并在服务器地址变更时给出一次显式确认（而非仅靠“能同步”背书）。

---

## 低（按主题归并）

### 时间与数值

- `lms_agent.c:1406` `GetTickCount() >= a.nextRetry` 与 `lms_notify.c:174` `GetTickCount() > s_ckDeadline` 为裸比较，49.7 天回绕后重试/自动解锁判断失效（其余各处已用无符号减法，唯此二处）。建议统一减法比较。
- `lms_msg_get_int`（`lms_net.c:253`）用 `atoi` 无范围检；`util_vercmp`（`util.c:446`）`sscanf %d` 无宽度限制。现均被各调用方二次范围检兜住，无实际绕过，建议归一化为 `strtol` 钳制并给 `sscanf` 加宽度。
- `lms_teacher.c:2263` 更新会话号用 `GetTickCount()`，进程内单调足够、跨重启碰撞概率极低，可接受（消息 session 的生成 :1475 已考虑周到）。

### 网络

- `ntp.c:121` `recvfrom` 丢弃源地址且不校验 originate 回显：同网段抢答可任意定钟（无 NTS 前至少应校验 originate 与源地址，成本极低）。
- `lms_teacher.c:1266` listen backlog 32，开机全班同时重连时可能溢出靠 TCP 重传恢复（慢但可用）；建议提高到 128。
- `lms_teacher.c:1158` `inet_ntoa` 非线程安全，当前仅在网络线程紧邻使用，实际安全；建议改 `inet_ntop` 防将来误用。

### 编码与路径

- `lms_zip.c:31` 用窄字符 `fopen(path)` 打开 xlsx：上层传入的路径若含 ACP 表达不了的字符会失败（其余模块已普遍转宽字符）。建议 `lms_zip_open` 改收 UTF-8 并内部转宽。
- `config.c` 段名/键名大小写敏感（`[Server]` 静默失效），且 `config_extra.c` 写回时不对含双引号/换行的值转义（`watermark.text` 等），存盘再读回会截断/错位。建议段名 `_stricmp`，写入时转义引号与反斜杠。
- CP_ACP 的三处刻意用法（`trayguard.c`、`util.c` ProgramData 路径、`lms_db.c` 路径转 UTF-8）本身正确（ANSI 字节自洽），但分散在多文件且只有局部注释，建议收敛到 `util` 并在一处写明约定（新维护者极易误改成 CP_UTF8）。

### 性能

- `lms_guard.c:273` 每轮扫描对全部进程 `OpenProcess+QueryFullProcessImageName`：进程多时每 1.5 秒一轮全表查询，老机房 CPU 可观。建议只对 block 名单命名命中的进程查路径（keep 侧已有 pid 缓存）。
- `util.c:126` 每条日志 `fflush`：可靠但慢；guard 高频日志场景下更明显。建议 ERROR 级别刷盘、DEBUG/INFO 缓冲（或定时刷）。
- `netguard.c ng_run_netsh` 超时不终止子进程（:158），与其余模块不一致，netsh 可残留僵住。建议超时 TerminateProcess。

### 工程与仓库

- `lms_teachui.c` 5410 行 / `lms_teacher.c` 3723 行 / `window.c` 1946 行单文件多职责（窗口、协议状态机、设备表、名单导入、签到明细同居一文件），已到可维护性拐点。建议按子系统拆 TU（设备表、名单导入、签到、批量动作各一份），哪怕先拆文件不改逻辑。
- `lms_rich_crc` 为死代码（见 M1），`config_write_sample` 仅转发（自动生成入口已统一，无调用方外的价值）。
- 构建：`build.bat` 与 `build_x86.bat` 约 140 行近乎完全重复，改一处易漏另一处（历史上 Sysnative/WOW64 类问题多与此有关）；MOVE_FAILED 时脚本 `exit /b 0` 会让 `build_all.bat` 及未来 CI 误判成功；无 `/WX`、无 `/analyze`、SQLite 每次全量编译；无 CI（仓库无 `.github/workflows）。
- 版本字符串：`version.h` 的 `APP_VER_STR` 与四段数字靠手工同步（注释已承认），建议构建后校验 exe FileVersion 与之相等，或在 rc 侧拼接。
- 测试：仅有 `tools/lms_e2e.py` 一类需要真实窗口点击与截图的手工联调，无单元测试覆盖纯函数层（编解码、zip/inflate、xlsx 解析、vercmp 都有 fixtures 却未自动化）。建议加一个 C 测试小程序（沿用 `tools/test_*.cpp` 风格）跑 fixtures + 边界帧（截断/超长/坏 base64/adler 不符等）。
- 仓库卫生：根目录 `stu.ico/stu.png/teacher.ico/teacher.png/_t.bat` 与未跟踪的 `docs/probe_*`、`tools/test_rtf_export.*`、`tools/fixtures/{1,2,3}.xlsx`、`legacy.xls`、`rtf_out.txt` 等游离产物；`bin/` 已被 `.gitignore` 忽略却又在 README 中被描述为 release 归档目录，且 `bin/` 里混有运行生成的 `config.lastgood.bak`、ini。建议清理未跟踪文件并把发布流程落成 `dist/` 脚本。
- `lms_notify.c` 有未提交修改（卡片尺寸与缩略图尺寸调整，`git diff` 已核，未发现功能性问题），合并前可顺手跑一遍 e2e 的富文本截图项。

### 已做对、无需改动的部分（供参考，避免回退）

- 帧协议的半截帧、长度上限处理（`lms_net.c`）；zip 中央目录与本地头的全程越界检查、inflate 的 limit 约束（`lms_zip.c`/`lms_inflate.c`）；SQLite 全部参数绑定、无字符串拼 SQL（`lms_db.c`）；PBKDF2-HMAC-SHA256 + 随机盐存密码（`auth.c`）；校时路径的溢出钳制与取消回调（`task.c`/`ntp.c`）；netguard 的 HKLM 双视图与“只删自有标记值”（`netguard.c` 前段）；watchdog 的节流与上下文注释密度。整体注释质量高于一般同类项目，多处对历史事故写了明确说明——问题主要是实现与注释/文档之间的漂移（S1 的安全模型、H1 的注释、H4 的数字、M14 的定位）。

---

## 修复优先级建议

1. **先堵提权面**：H1（删回退）、H2-2（.part 重验签）、S1（更新签名）。这三条构成学生→SYSTEM 的多条链。
2. **再修确凿功能 bug**：H3（位图释放 bug，改动小、收益高）。
3. **订文档与容量**：H4（数字订正 + FD_SETSIZE 断言）。
4. **鲁棒性批处理**：M1（rich 序号/CRC）、M2（数值饱和）、M4（大小上限）、M10（清零 last-error）——都是小改动，适合一次扫完。
5. **工程批处理**：构建脚本抽公共逻辑 + MOVE_FAILED 命名失败、e2e 之外补纯函数单测、teachui 按子系统拆文件。

以上均未改代码。需要的话可按编号下达修复指令，我逐条实现并在改完后双架构各编一次（`build_all.bat`）验证 0 error。
