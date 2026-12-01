# LAN Time Sync（局域网时钟同步）

Windows 下的局域网强制时钟同步工具（SNTP over UDP），纯 C 编写、无第三方依赖、单文件 exe。
主要面向**学校机房 / 考场**场景：一台教师机做时间源，学生机自动把系统时钟校准到它。

同一份代码还带一套**机房管理**：教师端 `teacher.exe` 看在线学生、推消息、批量下发参数、
组织签到；学生端 `timesync.exe` 锁屏确认、进程守护。两个独立程序，共用协议与配置格式。

## 功能

- **托盘常驻 + 图形界面**：状态（偏移 / RTT / 上次同步 / 下次同步）一目了然，可随时点「立即同步」。
- **Windows 服务模式**：安装为系统服务后以 SYSTEM 权限在后台持续校时，不用登录、不用 UAC。
- **非管理员也能同步**：托盘模式下点「立即同步」会自动走 UAC 提权（`--once` 子进程），结果回显到界面状态栏，不弹窗打扰。
- **本机时钟服务**：一键开启 W32Time NTP Server 并放行防火墙 UDP 123，本机即可充当时间源供他人同步。
- **开机自启动**：计划任务方式（最高权限），Explorer 没就绪时托盘图标自动重试。
- **密码保护**：从托盘打开主窗口 / 退出时可要求输密码，防学生乱改乱退。
- **配置完整性守卫**：配置文件被外部篡改（改成无效服务器、删文件等）时自动恢复到上次能同步成功的值。
- **互相看门狗**：服务与托盘进程互相看护，被杀后自动拉回；用户亲手停的服务不会被拉起。
- **桌面水印**：默认在桌面显示本机机器名，学生在机房一眼知道自己坐在哪台机器上（可关）。
- **网络防护（禁止打开网络设置）**：可选开启。写系统策略把「启用/禁用网卡」「网卡属性」全部置灰，网卡被 devcon/netsh/设备管理器强行禁用后自动启用回来（需管理员：装服务时由服务做，否则 `runas` 拉起提权子进程），IP/网关/DNS 被改后按快照还原。关掉开关或卸载时只撤自己写的那份策略。
- **日志**：默认写 `C:\ProgramData\LANTimeSync\time_sync.log`，等级可在配置里调。
- **机房管理**：教师端在线学生列表、单人/全体消息（可强制确认）、按组远程下发配置、
  进程保活/禁止、名单导入（.xlsx / CSV / 从 Excel 粘贴）与班级签到；学生端右下角消息卡片、全屏锁屏、签到结果回传。

界面按功能分 7 个标签页：**时间同步 / 系统服务 / 网络防护 / 安全 / 启动 / 水印 / 快捷**，底部「应用并保存」在任何页都能存盘。

## 快速开始

1. 到 [Releases](../../releases) 下载 `timesync.exe`（x64）或 `timesync_x86.exe`（x86），放到任意目录（portable 运行）。教师机再拿一个 `teacher.exe`（或 `teacher_x86.exe`），学生机不需要它。
2. 双击运行，在「服务器地址」里填时间源 IP（如教师机 `192.168.1.100`），端口一般 `123`。
3. 点「立即同步」（首次会弹 UAC，点「是」）。
4. （可选）点「安装为系统服务」，以后开机即在后台自动校时，GUI 都不用开。
5. （可选）教师机点「开启时钟服务」，本机就成为局域网时间源。

配置文件只认 **exe 同目录**：学生端 `student.ini`，教师端 `teacher.ini`。
第一次运行不存在时会自动生成一份带注释的默认配置；不会在 ProgramData 或其它目录再放 INI。
目录只读（比如装在 Program Files）时请在运行前手动放一份。

## 机房管理（teacher.exe / timesync.exe）

教师端是独立的 **teacher.exe**，学生端是 **timesync.exe**，不再靠 `[role]` 切换。
`teacher.exe` 读 exe 同目录的 `teacher.ini`，`timesync.exe` 读同目录的 `student.ini`；
首次运行自动创建。两边的 `[link]` 端口和密钥要一致。

**教师端（teacher.exe）**

1. `[link] port` 填监听端口（默认 8900），`token` 两端一致；直接运行 `teacher.exe`（配置就在它旁边）。
   关闭窗口就是退出 teacher.exe。
2. 界面分三个页签：

   **上课管理**
   - 在线列表：状态 / 机器名 / IP / 登录用户 / 班级 / 姓名 / 学号 / 签到 / 消息 / 偏差 / 心跳。
   - 班级选择旁的「切换班级」：**设定当前上课班级**。机房的机器是多个班轮流用的，
     名单里同一个 IP 在每个班各有一行很正常；切过去后，在线机器的 IP 会按该班名单
     重新对应成该班的学生（姓名/学号/班级都跟着变），列表、统计、签到都按这个班走。
     列表以名单为骨架：开机的显示在线/签到状态，没开机的显示「未上线」，不会一片空白。
     不属于本班的机器不混进来，状态栏会提示还有几台不在本班名单。
     按钮固定是「切换班级」，点一次就切到下拉选中的班，不会变成「显示全部」。
     开始签到也会自动把这个班设为当前班级。当前班级保存在
     `%ProgramData%\LANTimeSync\teacher.state`，重启 `teacher.exe` 后自动恢复；
     名单里已经没有这个班时自动回到未指定状态。
   - 消息推送：填标题正文，勾「需要学生点确认」；发给选中或全体广播。学生确认后列表打 ✓。
     发错可以点「撤回」：学生端已经弹出的弹窗会立刻自动关闭（只对最近一条、
     10 分钟内、且没有全部确认的消息有效）。结果显示在按钮下方：
     「已撤回：N 台关闭 · M 台未回执 · K 台已确认」。撤回不依赖学生点确认，
     学生端按 `(session,id)` 匹配，教师端重启后的同 id 消息不会误关。
     学生列表「消息」列：✓ 已确认、… 待确认、撤 已撤回、撤… 撤回中、撤? 未回执。
   - 课堂签到：选班级 → 开始签到 → 学生端锁屏显示姓名/班级 → 学生点「签到」→ 实时统计；
     结束或超时自动解锁，结果写 `%ProgramData%\LANTimeSync\attendance\时间戳.csv`。
   - 「未到 N 人」按钮：签到统计行右侧，未到 = 未签到 + 缺席，人数为 0 以外的任何值，
     统计行都会标红。点开是「签到明细」窗口：左栏未到（标注未签到 / 缺席 / 未上线），
     右栏已签到（带签到时间），两栏各带人数。窗口每秒跟随签到进度刷新，
     可「复制未到名单」（制表符分隔，直接粘进 Excel）或跳转导出 CSV。

   **学生管理**
   - 名单导入（三种，列都是 `班级,学号,姓名,IP,机号`，第一行可为表头）：
     **.xlsx**（读第一个有数据的工作表，自动处理合并的班级列、共享字符串、日期与补零学号）、
     **从 Excel 粘贴**（选中区域 Ctrl+C 后点「粘贴名单」，不落临时文件）、
     **CSV/TXT**（UTF-8 或 GBK 自动识别）。`.xls` 与加密 xlsx 不支持，会提示另存。
   - 每次导入先选处理方式：**追加到现有名单**（按「班级+学号」或「班级+IP」去重，
     重复的跳过并报数）或**清空后导入**（整份替换）。取消则不选文件。
   - 单个维护：新增 / 编辑 / 删除（也可双击一行编辑），IP 用来和在线机器对号入座。
   - 按班级筛选：只影响列表显示，不影响签到范围；新增时默认填当前筛选的班级。

   **系统设置**
   - 远程配置：勾选要下发的组（时间参数 / 水印 / 网络防护 / 进程守护），发给选中或全部，
     逐台显示确认/失败原因。守护组里 keep 是「必须保持运行」的全路径，block 是「禁止运行」的 exe 名。
   - 一键时间源：把本机设为 NTP 源，并把地址广播给全班。
   - 本机设置：监听端口 / 共享密钥，改完重启 teacher.exe 生效。

**名单存在哪**

- 名单库：`%ProgramData%\LANTimeSync\roster.db`（SQLite 3，单文件，可整份拷走备份）。
- 表 `roster`：`id, cls, sid, name, ip, seat, added_at`，另有 `cls` / `ip` 索引，方便外部工具按班查。
- 每次导入是**整表替换**，在事务里先清空再批量插入；写库失败会保留原名单并报错，不会出现"界面新、库里旧"。
- 从旧版本升级：库里为空时会自动把 `roster.csv` 迁进去，迁完把文件改名 `roster.csv.migrated`，之后不再读写 CSV。
- 签到结果仍是 CSV，Excel 直接打开；名单库只用 DB Browser for SQLite 之类的工具看即可。

**学生端（timesync.exe）**

- 快捷页「机房设置」填教师机地址 / 端口 / 密钥，保存后立即断开重连；也可以直接改 `student.ini`。
- 托盘常驻。Windows 服务负责校时、守护、网络防护；托盘负责连接教师机、消息卡片、签到锁屏。
- 消息卡片在右下角，需要确认时铺一层近乎透明的全屏遮罩，点不到下面的窗口；
  `Alt+F4` / `Esc` 被吞掉，确认后自动收起。
- 教师端下发的配置原子写入 `student.ini` 并热应用；守护策略 2 秒内生效。
- 断线 3→5→10→30 秒退避重连；未确认的消息由教师端在重连后补发，学生端按消息 ID 去重。

**通信**

- TCP，教师端监听 `0.0.0.0:8900`，学生端只连出（学生机不需要放行入站）。
- 帧格式：4 字节大端长度 + UTF-8 文本 `TYPE\nkey=value`；单帧上限 64KB。
- 10 秒心跳，30 秒无包判离线；共享 token 校验；不加密（局域网，token 只防误连和捣乱）。

**边界（先说清楚）**

- 全屏锁屏能挡住鼠标点击和普通键盘输入；`Ctrl+Alt+Del`、任务管理器强杀拦不住，
  需要驱动级才能彻底防。进程被杀后由服务看门狗拉回，未确认消息重连后重发。
- 结束别人的进程、拉起需要管理员权限的程序，必须装服务（SYSTEM）；只跑托盘时权限受限。
- **保活程序的运行身份**：服务里拉起的 keep 程序以**当前登录学生的身份**、在学生桌面上运行
  （拿不到登录会话时退化为去掉特权的受限令牌），不会以 SYSTEM 身份执行。
  原因：`student.ini` 若放在学生可写的目录，学生能改 `[guard] keep`；降权后最坏也只是以他自己的
  权限跑一个程序，不存在提权。需要管理员权限的保活程序请自行在程序侧处理。
- **部署建议**：把程序目录放在学生账户只读的位置（如 `C://Program Files\LANTimeSync`），
  并在两端设置共享密钥。密钥留空时教师端会在状态栏与日志里给出警告。
- 教师端单个进程最多带 **511** 台学生（`FD_SETSIZE=512`，监听占一个）；超过后新连接会被静默丢弃。
  这个上限由 `build.bat` 的 `/DFD_SETSIZE=512` 决定，机房更大就调大它。
- 名单按 IP 绑定；DHCP 换地址会失配，匹配失败时按机号（机器名）兜底。
- 名单字段长度上限：班级 / 学号 / 姓名各 32 字节、IP 46 字节、机号 16 字节（UTF-8），
  即汉字约 10 个。超长会按字符边界截断（不会出现半个汉字的乱码），但请尽量控制在范围内。
- 同一个签到班连续签到两次时，上一次的结果会被清空：第二次没来的人记为缺勤，
  不会沿用上一次的"已签到"。

## 配置说明

示例（`config-test/teacher.ini`、`config-test/student.ini` 是可直接改的模板）：

```ini
[server]
address = "192.168.1.100"   ; 时间源 IP 或主机名
port = 123

[sync]
interval_minutes = 60       ; 常规重同步周期（分钟）
retry_seconds = 10          ; 上次失败后多久重试（秒）
timeout_ms = 3000           ; 每次 UDP 请求超时（毫秒）
max_offset_ms = 5000        ; 偏差超过它才校正
min_offset_ms = 200         ; 低于它视为已准，不写时钟
force_enabled = true        ; 校时总开关
force_flag = true           ; true=激进模式，小幅漂移也校
sync_on_start = true        ; 启动即同步一次
allow_large_offset = true   ; true=允许跨年式大跳变

[service]
enabled = false             ; true=以 Windows 服务方式运行

[log]
file_enabled = true
file_path = "C:\\ProgramData\\LANTimeSync\\time_sync.log"
level = "info"              ; debug/info/warn/error

[watermark]
enabled = true              ; 桌面水印开关
text = ""                   ; 空=显示机器名；可用 %COMPUTERNAME% 做模板

[netlock]                   ; 网络防护（默认关）
enabled = false             ; 总开关；开=写 HKLM 策略锁网络设置
block_ui = true             ; 禁止启用/禁用网卡、禁止改网卡属性
hide_settings = false       ; 同时隐藏「设置」里的网络页（Win10/11，写用户 hive）
reenable_adapter = true     ; 网卡被禁用后自动启用回来
restore_config = false      ; IP/掩码/网关/DNS 被改后按快照还原（会打断 DHCP 续租）

[role]
mode = student              ; 兼容旧配置；实际由运行哪个 exe 决定

[link]
teacher = "192.168.1.100"   ; 学生端要连的教师机
port = 8900                 ; 教师端监听端口
token = ""                  ; 共享密钥，两端一致；空=不校验（机房建议设置）
heartbeat = 10              ; 心跳秒数

[guard]                     ; 进程守护（教师端可远程覆盖）
enabled = false
interval_ms = 1500
; keep1 = "C:\Program Files\Exam\exam.exe"   ; 退出即拉起（全路径）
; block1 = "game.exe"                        ; 发现即结束（exe 名）
```

`[netlock]` 说明：策略写在两处 ——
`HKCU\SOFTWARE\Policies\Microsoft\Windows\Network Connections`（这类策略在 ADMX 里是
**User 配置**，网络连接面板只读这一份，只写 HKLM 时菜单项不会变灰）与
`HKLM\SOFTWARE\Policies\Microsoft\Windows\Network Connections`（机器级残留 + 安装标记）。
值：`NC_LanConnect`/`NC_LanProperties`/`NC_LanChangeProperties`/`NC_AddRemoveComponents`/
`NC_RenameLanConnection` 等 = 0，并置 `NC_EnableAdminProhibits` = 1 才对管理员生效；
每个写过的 hive 都带属主标记 `LANTimeSyncOwner`，解除时只删带标记的值，不碰域 GPO 下发的内容。

网卡自愈需要改设备树状态（`DIF_PROPERTYCHANGE`），只有管理员能改：
装成服务时由服务（LocalSystem）直接恢复；只跑界面的情况下，守护线程发现网卡被禁用后
会 `runas` 拉起自己跑 `--netlock-fix` 去恢复（UAC 会弹一次，关掉 UAC 提示或提权运行则不弹）。

界面上的「应用并保存」会写回该文件；也可用「用记事本编辑」直接改。

## 命令行

```text
timesync                      托盘常驻运行（按配置决定是否走服务）
timesync --install-service     安装为 Windows 服务并启动
timesync --uninstall-service   卸载服务
timesync --service-start       启动服务
timesync --service-stop        停止服务
timesync --once                只同步一次并退出（供提权调用）
timesync --netlock-apply       写入网络防护策略（提权子进程，写完即退）
timesync --netlock-remove      撤销本程序写入的网络防护策略（提权）
timesync --netlock-fix         把被禁用的网卡重新启用（提权，供守护线程代劳）
timesync --netlock-selftest    自检策略读写逻辑（不需要管理员）
timesync --config <file>       指定配置文件
timesync --tray                启动时只进托盘，不弹主窗口
timesync --help                帮助

teacher.exe                    教师端（机房管理）
teacher.exe --config <file>    指定配置文件（默认 teacher.ini）
```

## 自己编译

需要 Visual Studio C++ 工作负载（含 MSVC）+ Windows SDK 10，目标 Win7 SP1 及以上：

```bat
build.bat        :: 编译 x64，输出 bin\timesync.exe 和 bin\teacher.exe
build_x86.bat    :: 编译 x86，输出 bin\timesync_x86.exe 和 bin\teacher_x86.exe
build_all.bat    :: 两个都编
```

脚本会自动定位本机最新的 MSVC 工具集与 SDK，无需手动配环境变量。

`tools/localntp.c` 是一个本地测试用 SNTP 服务器（已附 `tools/localntp.exe`），联调时可用它冒充时间源。

## 目录结构

```text
src/            全部源码（C，无第三方依赖）
  main.c        入口、命令行分发、托盘/服务两种运行模式
  window.c      托盘 GUI 主窗口
  task.c        同步 worker（定时 + 立即同步）
  ntp.c         SNTP 客户端（UDP，最多 3 次采样取最优）
  timeset.c     写系统时钟 + 提权
  service.c     Windows 服务安装/启停/查询
  ntpserver.c   本机 W32Time NTP Server 开关 + 防火墙放行
  config.c      student.ini/teacher.ini 解析、保存、自动生成
  cguard.c      配置完整性守卫（防篡改回滚）
  netguard.c    网络防护（策略锁 + 网卡自愈 + 配置还原）
  trayguard.c   反向看门狗（服务拉回托盘）
  startup.c     开机自启动（计划任务）
  auth.c        密码保护
  watermark.c   桌面水印
  util.c        日志、单实例、状态锁等基础件
  lms_proto.h   机房管理协议常量
  lms_net.c     TCP 帧收发（长度前缀 + 文本键值）
  teacher_main.c  教师端独立入口（teacher.exe）
  lms_agent.c     学生端：连接/心跳/指令分发
  lms_studentcfg.c 学生端「机房设置」对话框
  lms_teacher.c   教师端：监听/在线表/消息/签到状态机
  lms_guard.c   进程保活与禁止
  lms_roster.c  名单解析（CSV/TSV/剪贴板）、导出
  lms_db.c      名单持久化（SQLite：建表/整表替换/迁移旧 CSV）
  lms_xlsx.c    xlsx 名单解析（工作表/共享字符串/合并单元格/数字格式）
  lms_zip.c     最小 zip 读取（xlsx 容器）
  lms_inflate.c raw deflate 解压（puff 风格，零依赖）
  lms_notify.c  学生端消息卡片、全屏阻断层、签到锁屏
  lms_teachui.c   教师端「机房管理」窗口（只链进 teacher.exe）
tools/          localntp 测试用 SNTP 服务器、lms_e2e.py 联调脚本、
                mk_roster_xlsx.py 生成 xlsx 名单样本（fixtures/）
src/third_party/sqlite/  SQLite amalgamation（3.54.1，只链进 teacher.exe）
config-test/    示例配置模板
bin/            编译产物（release 的 exe 也在这里归档）
```

## 系统要求

- Windows 7 SP1 及以上（x64 / x86 均有对应版本）。
- 改系统时间需要管理员权限：服务模式自带 SYSTEM 权限；托盘模式首次同步走一次 UAC 即可。
