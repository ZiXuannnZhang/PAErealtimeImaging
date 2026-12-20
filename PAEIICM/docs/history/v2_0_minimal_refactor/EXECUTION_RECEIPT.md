# FPGA Control 2.0 单电机极简版执行回执

## 1. 总体结论

**PASS**　2026-12-19，独立工作树 `refactor/minimal`。G1、G2、G3 均通过，T01–T10 离线验证通过。没有访问真实 COM 设备。按用户最终确认，保留 `fpga_control/src/` 的全部 20 个旧文件并排除构建，旧 INI 禁读，以第 4 节所列证据替代本次哈希复算。

|阶段|本地实现提交 SHA|内容|
|---|---|---|
|1|56d522158425683b26fed1660cec6d25fae84412|规格与复核原文、独立核心、串口和模拟、核心测试|
|2|c48521892adad5b0705f3fa28865cc65abe906dc|Qt 界面、持久化、构建部署与 UI 自动化|
|3|7f83dddf3e1a0fe56e9be5a481cc417810783629|离屏字体、只读目录验证、丢失已验证句柄后重新握手|

本回执另作第 4 阶段本地提交。使用 `git log --format="%H %s" bf63d8d..HEAD` 可连同回执自身列出全部提交。未 push。

可运行文件为 `bin/PAimage_FPGA_Minimal.exe`，562,238 字节。SHA-256 为 `248514C8346D392F080F17EC27DBA6896EA61413A9AF8E18643078C4B43151E4`。运行时保留同目录 Qt、MinGW DLL 和插件。正常启动配置路径为 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`。

## 2. 静态复核

以 `bf63d8d..7f83ddd` 统计，35 个文件，新增 3,729 行、删除 433 行，含执行与复核两份输入文档，不含本回执。MinGW 13.1.0、Qt 6.8.0、Ninja、Release、C++17，启用 `-Wall -Wextra -Werror`，编译警告 **0**。CMake 提示缺少可选 Vulkan 头。windeployqt 有 3 条部署警告，涉及翻译目录、DX 编译器和从 PATH 查找运行库。已核对部署目录，离屏测试和独立真实窗口均成功启动。

|v2.2 项目|复核结果|
|---|---|
|§0、§5 工程边界|CMake 明列核心和界面源文件，不引用旧宿主、上层源码或测试。原单机 src 保留且没有加入目标。资源版本 2,0,0,0，描述 PAimage FPGA Control Minimal。|
|Core 零 Qt|核心仅含标准库及 Win32 串口，无 Qt、JSON、文件流依赖。objdump 查看核心测试程序，仅导入 KERNEL32、msvcrt、libgcc_s_seh-1、libwinpthread-1、libstdc++-6。模拟器独立解码并按通道事件推进，不调用编译器。|
|D1、D4|输出和计数使用 0、3、4、5、6、7，槽 1/2 掩码和基础块清零。DIR0 高顺时针、低逆时针。三轴参考仅保留在 core/MultiAxisReference.h 的禁用块中，新 UI 不提供原多轴等入口。|
|D2、D3|锁频只改变生效值与只读蓝字。Qt 层 QJsonDocument、QSaveFile 保存 schemaVersion 1，记录手填频率和锁频开关。离线检查、启动共用快照与保存逻辑。|
|§2 传输与编译|115200 8N1，无流控，DTR/RTS 禁用，20 ms 分片、900 ms 事务。严格 CAPS、帧长、校验、ACK 和 REJECT。检查时钟范围、Q 绝对延迟、同周期配对、组内宽度、末组及有限计数。连续任务用非零 run_end 占位。|
|§3 控制与恢复|单工作线程、连接和操作代次、可取消背景事务。先预检和自检，再发一次 START。启动丢 ACK 转停止。STOP 后独立查 IDLE、quiescent、fault，最多两轮。未确认锁原口并拦关窗，人工解锁需二次确认。丢失已验证句柄后需重新连接。|
|§4 界面|固定连接和运行区，电机区可滚动，日志上限 500 条。三页、七行时序、六路计数、六项遥测、原始 STATUS 和过期标志均已接入。|

## 3. 离线执行结果

### 命令与门禁

在本目录运行 `build.cmd -Test`，最终退出码 **0**。构建日志保留在 `build/test.log`。G1 使用 `build\minimal\paf8_core_tests.exe`，退出码 **0**，T01、T03–T09 PASS。G2 由脚本依次调用同一核心测试程序和 `bin\PAimage_FPGA_Minimal.exe --test-ui --config <临时目录>\config.json --log <临时目录>\ui.log`。GUI 使用 Start-Process -Wait -PassThru，退出码 **0**。临时目录由脚本在 %TEMP% 下生成并在成功后清理。

最终输出摘录如下。

```text
T04 STEP=2,27,52,77,102 DAQ=10,110 end=200 gap=22 duration=103 counts=5/2
T06 interrupt cmd=33 STOP latency=16 ms
interrupt cmd=38 STOP latency=0 ms
interrupt cmd=37 STOP latency=0 ms
interrupt cmd=36 STOP latency=15 ms
paf8_core_tests exit=0
T02 PASS manual=12 wire_width=700 save_failure_blocked
T10 PASS
--test-ui exit=0
```

|用例|结果|验证证据|
|---|---|---|
|T01|PASS|慢握手禁重入，忙端口、错误版本、短初始帧释放句柄。握手中关窗无迟到绿态，正常连断和空闲拔线通过。|
|T02|PASS|无配置使用默认值，未失焦宽度 12 μs 离线保存且零开口、零报文。重载后改为 14 μs，CONFIG 为 700 ticks。非法文本不覆写。临时目录拒绝新建文件时保留已修改且不发 CONFIG。|
|T03|PASS|双 Q 200 → 100 → 手填 25/35 Hz，重勾及解锁正常，外触发频率不变，JSON 保留原值。|
|T04|PASS|P=4、N=5，CONFIG 251 B、AUX 13 B、MOTION 62 B 全字节匹配独立手算向量。stepPeriod 25、gap 22、end 200、duration 103。预览与模拟边沿见上，回报 STEP 5、DAQ 2。|
|T05|PASS|连续推进 420 ticks，STEP 17、DAQ 5，未提前 DONE。饱和显示“已达计数上限”并继续运行。停止确认后可启有限任务。|
|T06|PASS|CONFIG、AUX、MOTION、运行轮询分别抢占，模拟请求至首个 STOP 写出耗时见上，按整毫秒记录。没有迟发 START。START 和 STOP 丢 ACK 均查状态，绿色按钮先停后断。|
|T07|PASS|已运行接管、FAULT 锁定、ARMED 清理、失联拦截关窗及换口、原口恢复、未连接直停与开口失败均通过。|
|T08|PASS|八槽不同计数仅显示 11、44、55、66、77、88。错编号、短帧、FAULT、意外 IDLE/ARMED、故障码、超时均不替换有效计数。断线标过期。|
|T09|PASS|空白、非法整数、0.019 μs、负 Q 叠加越界、首脉冲越截止、计数与时长溢出被拒。0.02 μs 和尾沿等于截止通过。|
|T10|PASS|最小尺寸三页自动检查，十张 PNG 逐张目视复核，独立窗口关闭与隔离复核通过。|

首次部署未包含 qoffscreen.dll，已加入部署脚本。初次离屏截图中文缺字，已显式载入系统字体并增加字形检查。初版 T07 测试期望未确认态可请求直接关窗，已改为验证拒绝关窗、原口停止后再放行。只读目录用例改为在独立临时目录拒绝创建文件，最终整套重跑通过。

### G3 截图和真实窗口

截图使用 `Start-Process -FilePath .\bin\PAimage_FPGA_Minimal.exe -ArgumentList "--screenshot $env:TEMP\paimage_fpga_v2_shots\minimal --config $env:TEMP\paimage_fpga_v2_shots\sample.json --log $env:TEMP\paimage_fpga_v2_shots\shots.log" -Wait -PassThru -WindowStyle Hidden`，退出码 **0**。以下文件均位于 `C:\Users\yyps\AppData\Local\Temp\paimage_fpga_v2_shots\`。所有板端状态来自模拟固件。

|PNG 文件名|目视结果|
|---|---|
|minimal_disconnected.png|蓝色未连接，开始禁用，红色停止可见。|
|minimal_connecting.png|灰色连接中，表单锁定，日志可见。|
|minimal_connected_channels.png|绿色已连接，六路引脚与两处蓝色锁频值完整。|
|minimal_timing_overview.png|七行全览，窗口 1e+08 和各行副标题无裁切。|
|minimal_timing_detail.png|首周期窗口 100000 μs，DIR 及引脚副标题完整。|
|minimal_timing_continuous.png|连续手动停止提示明确，四周期可见。|
|minimal_status_running.png|实时回报、六项遥测、六行计数和原始报文清晰。|
|minimal_status_done.png|DONE、空闲、末帧 STEP 21 和 DAQ 6 保留。|
|minimal_uncertain_alert.png|红色停止未确认提示、原串口、恢复入口和日志可见。|
|minimal_compact_1060x660.png|停止按钮完整，左栏可滚动，七行副标题、窗口数字和底部状态栏完整。|

正常 Windows 平台以 `--config %TEMP%\paimage_fpga_v2_shots\smoke.json` 启动真实进程 PID 37248。标题“FPGA Control 2.0 · 单电机极简版”，窗口句柄 36901698，Responding=True。未连接时 CloseMainWindow 返回 True，69 ms 后退出，退出码 **0**，无阻塞弹窗。

## 4. 隔离性复核

- 主工作树 `v1-baseline` 的 HEAD 为 `bf63d8d`，执行前后 `git --no-optional-locks -C D:\Antigravity\PAEFPGAMODULE status --short` 均无输出。原 `fpga_control\bin\PAimage_FPGA.exe` 前后均为 **1,360,351 字节**。
- 独立工作树相对基线全部变更均在 `fpga_control/`。根目录 `src/`、`tests/` 和 `fpga_control/src/` 无差异。未改主树文件，未 push。Git 仅维护本地工作树与提交所需元数据。
- 旧 `fpga_axes_v7.ini` 严格禁读禁写。按用户确认采用替代证据。核心、新 UI 和测试无旧 INI 引用，全部执行使用临时 JSON。真实窗口启动至关闭期间 FileSystemWatcher 监测旧配置父目录的名称、写入时间、大小及属性变更，**0 个事件**。历史 `VERIFICATION_RECEIPT.md` 第 17 行记录 1,578 字节，SHA-256 为 `931BCFFFA9CCE38F78F6C1C62318E57B170F0D954D1FB0AF91B501195D96A0C4`。这是历史记录，本次未打开旧文件、未重新计算哈希。
- `Z:\scz\正点原子` 仅只读核对指定 RTL 的 paf8_core.sv 与 paf8_channel.sv，无写入。未改参考上位机及副本。

## 5. 实机待测项清单

|项目|状态|
|---|---|
|真实 COM 连接、断开、运行接管和拔线检测，核对原板恢复|待实机验证|
|示波器测 J3-17 STEP 组内周期、宽度、组间隔及末组|待实机验证|
|J3-19 DIR 建立时间、高低电平及指定观察面顺逆时针|待实机验证|
|J3-21 Ch7 的物理触发数与 STATUS 计数|待实机验证|
|有限、连续运行中停止后各路空闲电平及响应时间|待实机验证|
|J3-29 laser_active 忙态报警实际行为，AUX=0 仅禁用八路选通|待实机验证|
|与 PAimageReceiverDiagnostics.exe 联调并复核零丢包|待实机验证|

## 6. 复核问题修复与复验记录

针对独立复核指出的 4 项非阻塞小问题已完成精准修复与全量回归验证：

1. **`Connecting` 态停机不误锁 `Uncertain`**（`core/FpgaController.cpp:82`）：将 `cancelConnect` 条件调整为 `view.state == S::Connecting && !view.verified`，确保未完成 `CAPS` 握手前点击“停止运行”或关窗均直接取消握手、释放句柄回 `Disconnected`，同时保留已验证板卡初始 `ARMED` 清理链路。在 `tests/CoreTests.cpp` 新增 `abortConnect` 回归断言。
2. **离线检查写盘失败日志措辞区分**（`ui/MainWindow.cpp:229`）：按 `run` 区分输出 `"保存失败，已阻止启动：..."` 与 `"保存失败：..."`，并在 `tests/UiSelfTest.cpp` 补充离线检查与启动双路径断言。
3. **`tools/build.ps1` 兼容 PowerShell 7 (`pwsh`)**（`tools/build.ps1:27-44`）：将 `.GetAccessControl()` / `.SetAccessControl()` 替换为 `Get-Acl` / `Set-Acl`（桌面版 5.1 显式载入 `$PSHOME\Modules\Microsoft.PowerShell.Security` 防止 `pwsh` 继承 `PSModulePath` 冲突），并在 `try/finally` 中移除 `Deny` ACL 规则后清理临时目录。
4. **Q 通道非有限频率精确报错定位**（`core/Paf8Protocol.cpp:57-68`）：在调用 `c.lockedHz()` 前先校验全部可见通道的 `frequencyHz` / `widthUs` / `delayUs` 有限性与正数要求，并在 `tests/CoreTests.cpp` 补充 Q 通道 `+Inf` / `NaN` 报错字段单测。

### 复验结果与产物
- **最新可运行文件**：`bin/PAimage_FPGA_Minimal.exe`，**563,174 字节**，SHA-256 为 `A62204FE6225CD0223D8E26C622EB3D6C0B5C0A1C712B7D830CCD45496373D35`（`-Wall -Wextra -Werror` 零警告）。
- **`build.cmd -Test`（Windows PowerShell 5.1）**：退出码 **`0`**，`paf8_core_tests exit=0`（T01、T03–T09 PASS，含 `abortConnect` 与 Q 非有限频率回归），`--test-ui exit=0`（T01–T10 PASS，含只读目录 ACL 阻断及离线/启动双文案校验），临时目录自动清理。
- **`tools/build.ps1 -Test`（`pwsh` 7.6.11 Core）**：退出码 **`0`**，`paf8_core_tests exit=0`，`--test-ui exit=0`，临时目录自动清理。
- **离线截图更新**：已使用最新二进制重新生成 `%TEMP%\paimage_fpga_v2_shots\minimal_*.png` 共 10 张（退出码 **`0`**），亲测 `minimal_uncertain_alert.png` 重复端口前缀已消除、`minimal_compact_1060x660.png` 布局无裁切。
- **隔离性复核**：主工作树 `v1-baseline`（`bf63d8d`）`git status --short` 为空，旧 `PAimage_FPGA.exe` 仍为 `1,360,351` 字节；上层 `src/`、`tests/` 及 `fpga_control/src/` 零改动。
