# FPGA Control v2.3 与 PAF8 v6.8 执行回执

## 1. 总体结论与本地提交

按 [v2.3.1 计划](V2_3_ENHANCEMENT_PLAN.md) 和 [复核记录](V2_3_ENHANCEMENT_REVIEW.md) 实施。上位机零警告构建，两个环境下的本机自动化、静态检查和离线截图复核通过。固件交付范围为源码、测试台、脚本和说明。**未运行 Vivado、bootgen，未烧卡，未验证实际引脚或接收端首帧。**

分支 `refactor/minimal`，起点 `1fa643e0469089d97ecd5f50a2cfaef90c9e0e1d`，未 push。

| 本地提交 | 内容 |
|---|---|
| `28dda27eb5372a1b558fa7289aa147689eed8f5f` | 纳入起点已有的两份未跟踪任务文档，准备 v6.8 固件 |
| `3189344ce37a1fdd85474f4ba562ef68a7bc53ba` | 上位机、迁移、控制器、独立模拟器、测试与部署 |
| `772b1dbcb4c6a79fa6bd942527fd91f4ac2afd01` | 两份日志、原始协议帧和 14 张截图 |

回执独立提交，其自身 SHA 由 `git log -1 --format=%H -- V2_3_EXECUTION_RECEIPT.md` 查询。完整列表用 `git log --oneline 1fa643e..HEAD`。

本机部署文件为 `bin/PAimage_FPGA_Minimal.exe`，FileVersion 2.3.0，607549 字节，SHA-256 为 `873A185089806260CAA3AAEA0FD7EAAC4F65B83C9E6E7B3A285EC64CEB975ACE`。构建产物按仓库规则忽略。旧程序一度占用默认文件，首次验证使用独立目录。占用解除后在默认路径重新完整构建，已清理临时副本。

## 2. 静态复核

- **上位机**　Ninja 输出 `-std=gnu++17 -Wall -Wextra -Werror`。CMake 的 paf8_core 仅包含配置、协议、串口和控制器，链接 kernel32。在 core 内检索未见 Qt、文件持久化、JSON 或模拟器调用编译器的路径。ConfigStore 使用 QJsonDocument 与 QSaveFile。模拟器从报文独立解码，跳过无边沿的倒计时区间，按事件拍推进。支持本程序的单轴分组和无电机报文，未将其作为多轴 RTL 的完整替代。
- **时序与控制**　启用掩码来自同一组开关。Q 延迟相对同组 Clock，取选中组最晚的绝对首 Q 为 Tref。等待向上取整后按基准周期对齐，B 只加到启用的 Ch0、Ch7。检查截止、计数上限及正式窗口内的完整脉冲。连续模式越过 run_end 仍运行。连接重新检查 CAPS，未确认停机保留原端口锁定。提前计数保护使用单调时钟和 0.5 s 容差，走原 STOP 与 STATUS 确认流程。主机估算不能替代硬件测量。
- **RTL**　[核心](firmware_v6_8/rtl/paf8_core.sv) 的扫描方向索引受 scan_axis < 3 保护。无电机要求双轴为 255、长度恰为 54、enable_mask 低三位全零。公共校验保留 run_id、ARMED、非零且最高位为零的 run_end。54 B 不启用分组，三个电机组参数清零。主机另清零 base_dir 和 scanDuration。有电机校验、CONFIG、AUX、STOP、STATUS 和 laser_active 沿用原逻辑。CAPS 为 6.8。
- **测试台**　[核心测试台](firmware_v6_8/sim/tb_paf8_core.sv) 保留既有用例，新增逐例新 CONFIG、MOTION 和 START 双拒绝、持续监测 STEP/DIR、有限 DONE 与连续 STOP、短延迟首沿和 64 位借位检查。低字取 64，在第 63、64 拍观察真实借位，不强制改动 DUT。原分组测试台保留，尚未运行。
- **脚本与输入**　[静态检查](tools/check_firmware.ps1) 已接入 -Test。核实 7 个 RTL、8 个测试台、XDC、FSBL，创建工程、BIF、实现、bootgen 和镜像核查使用 paf8_v6_8.bit，网表和门级脚本同步使用 v6_8 路由检查点。FSBL SHA-256 为 `e69bc124d76f6eeecaebd1ff6a5fb354576f41937571d61b0c6458762a8eb569`。保留原版文档并在开头标注适用范围。

## 3. 本机离线执行

| 环境与命令 | 实际结果 | 日志含 CONFIG、AUX、MOTION、START 十六进制帧 |
|---|---|---|
| Windows PowerShell 5.1.26100.10248，`build.cmd -Test` | 清理后 20 个构建步骤完成，命令、核心测试、UI 测试均退出 0 | [ps51.txt](verification/v2_3/ps51.txt) |
| PowerShell 7.6.9，`pwsh -NoProfile -File tools/build.ps1 -Test` | 增量构建无待编译项，重新部署并实跑测试，三项退出码均为 0 | [pwsh7.txt](verification/v2_3/pwsh7.txt) |

两份日志检索 warning 和警告共 0 处。CMake 有可选 WrapVulkanHeaders 未找到的信息。固定 Qt Widgets 高度依赖具体 kit，本次按 objdump 导入项部署 Qt Core、Gui、Widgets、MinGW 运行库及 Windows、offscreen、ICO 插件，未屏蔽编译诊断。日志仅规范化行尾空白。GUI 均通过 Start-Process -Wait -PassThru 启动，使用 --config 指向 %TEMP% 和离线模拟器。截图命令 --screenshot 退出 0。

| 项目 | 本机结果与证据 |
|---|---|
| E01 | 通过。六行独立编辑，改 Q 不改电机或 DAQ，旧锁频控件已移除。 |
| E02 | 通过。两组 Clock/Q 联动，激光总关保留组选择，总开无组选中及全关拒绝。 |
| E03 | 通过。6.7 有电机预热启动，无电机在 CONFIG 前阻断并提示更新 BOOT.bin。 |
| E04 | 通过。6.8 无电机双轴 255、54 B、方向和扫描时长为零。 |
| E05 | 通过。N=10、P=2 时 G=5，启用 DAQ 发 5 次，N=0 越过截止仍运行，STOP 后空闲。 |
| E06 | 通过。首 Q 延迟为零的黄金算例见 A04。 |
| E07 | 通过。非法生效秒数、超界时长、首脉冲放不下、正式窗口缺脉冲均拒绝，关闭预热恢复原始延迟。 |
| E08 | 通过。UI 自动断言和下表目视复核覆盖 B、DIR、版本、预热与正式状态切换。 |
| E09 | 通过。v2 往返，v1 首次备份且不覆盖，确认前启动禁用，离线检查保存后解锁。 |
| E10 | 本机部分通过。两套环境均输出 E10 static PASS、核心和 UI 退出 0。隔离核对见第 4 节。 |
| A01 | 通过。仅电机 0x01、仅激光 1 为 0x18、默认 0x99。只关电机时摘要仍列激光 1 与 DAQ。 |
| A02 | 通过。6.7 → 6.8 → 6.7 三次握手，断开清空版本，再次阻断无电机。 |
| A03 | 模拟器通过，RTL 仅静态复核。0x19、0x1A、0x1C，46/62/78 B 和返回轴 1 均拒绝，后续 START 失败，三个 STEP 无沿。另测非法截止、6.7 拒绝及 6.8 有限与连续对照。 |
| A04 | 通过。B=250000000，首 STEP/DAQ=250005000，截止 275000000，STEP/DAQ 各 5，Clock/Q 各 55，逐沿连续。 |
| A05 | 通过。W=100 s，偏移 139/223 都为 1，19/131 都为 705037704，首沿 5000005000。有限截止 5025000000，Q 计数 1005。连续越过 5005000000 后 Q 计数 1006，STOP 可停。 |
| A06 | 通过。双组含 1 Hz 慢 Q，Tref=25000000，W=0.1 s 得 B=30000000，W=0.100000001 s 得 B=35000000。短窗口拒绝，异频标记有效。 |
| A07 | 通过。在 125000000 和 249999999 拍停止，推进超过原截止后无迟发。重启重新计时。分别注入 Ch0、Ch7 提前计数，自动 STOP，界面留异常原因。断线进入 Uncertain。 |
| A08 | 通过。仅 Clock 和仅 Q 都关闭该组，保留完整组。手填电机 8 Hz、DAQ 6 Hz 按旧有效 10 Hz 载入并记录差异。清空 W 后关闭激光可仅电机启动。 |

T01–T10 原回归均通过，T03 按明确需求替换为独立频率测试。包含未失焦编辑、只读目录写入失败阻断、连接中取消、直接急停、丢 ACK、抢占停止、断线锁定、状态计数、非法输入及紧凑窗口。

### 离线截图逐张复核

| 截图 | 目视结果 |
|---|---|
| [未连接](verification/v2_3/ui_disconnected.png) | COM3 可编辑，启动灰显，停止可见。 |
| [连接中](verification/v2_3/ui_connecting.png) | 连接按钮和编辑区锁定，停止可用。 |
| [已连接](verification/v2_3/ui_connected_channels.png) | 绿色连接状态，启用行白字，激光 2 灰显并保留数值。 |
| [异频](verification/v2_3/ui_async_channels.png) | 六行启用，激光 2 Q 为 8 Hz，电机和 DAQ 仍为 10 Hz，摘要提示不锁相。 |
| [全览](verification/v2_3/ui_timing_overview.png) | 密集脉冲为色带，DIR 与禁用行可区分。 |
| [首周期](verification/v2_3/ui_timing_detail.png) | 100000 μs 窗口，首沿在左侧，轴标可见。 |
| [连续](verification/v2_3/ui_timing_continuous.png) | 每周期 4 STEP，连续提示与各行间距一致。 |
| [正式运行](verification/v2_3/ui_status_running.png) | PAF8 v6.8、RUNNING、实时计数与原始帧可见。 |
| [完成](verification/v2_3/ui_status_done.png) | DONE 标出历史计数，电机 21，Clock、Q、DAQ 各 6。 |
| [预热](verification/v2_3/ui_warmup.png) | 默认 Q 延迟 100 μs，输入 5 s，虚线 B=5.1 s，总计 5.6 s。激光波形跨越边界。 |
| [无电机](verification/v2_3/ui_no_motor.png) | STEP、DIR 标为未启用，方向灰显，DAQ 保留，虚线可见。 |
| [倒计时](verification/v2_3/ui_countdown.png) | 6.8、估算剩余、仅激光提示无裁切，模拟 STEP、DAQ 计数为零。 |
| [紧凑窗口](verification/v2_3/ui_compact_1060x660.png) | 1060×660 下左侧摘要需滚动，停止和底部实际输出可见，关闭预热后无虚线。 |
| [停止未确认](verification/v2_3/ui_uncertain_alert.png) | 红色恢复原口提示、解除锁定入口清晰，启动禁用。 |

## 4. 隔离性复核

主工作树前后 `git --no-optional-locks status -sb` 仅显示 v1-baseline，HEAD 为 bf63d8d。旧 PAimage_FPGA.exe 为 1360351 字节，前后 SHA-256 均为 `70D95D3330A3C1DEFB87A83D7A10C48E711CBDF3122CB7FC90CCDC34452F00D9`。相对起点的文件列表只含本工作树 fpga_control，未改变上层 src、tests 或 fpga_control/src。

未读写旧 fpga_axes_v7.ini，未为核查而打开它。Z 盘仅作只读复制和查询，未写入。逐一比较源与副本的 17 个 RTL、测试台、约束及 FSBL 文件，仅预期修改的 paf8_core.sv 和 tb_paf8_core.sv 有差异。未改动旧上位机及其他副本。

## 5. 待办清单

**待 Vivado 机器执行**

1. 按 [BUILD_AND_FLASH.md](firmware_v6_8/BUILD_AND_FLASH.md) 在 Vivado 2020.2 运行完整仿真，核对 A03、DONE、连续、短边界与借位，补跑 nested、sync 分组、UART、激光专项及实现后的门级检查。第 8 节已补齐本地向量工具。-Standalone 仅覆盖前四个测试台。
2. 综合、实现并审查时序、引脚、DRC，生成 paf8_v6_8.bit 和路由检查点。用 bootgen 打包并核对 BOOT.bin，备份原卡，断电更新 SD，读回校验。上述步骤均待执行。

**待实机验证**

1. 实板核实双版本门禁、无电机反例、有限完成、连续停止、预热中途及边界前停止、重启、断线恢复与长延迟。保留串口帧和仪器记录。
2. A09 对高有效和低有效各测一次，检查 CONFIG 切极性、空闲电平、START、预热边界和 STOP。同步记录两组 Clock/Q、STEP、DAQ_SYNC 及采集端首帧，确认预热期无有效 STEP、DAQ 及本轮采集帧，正式期相位和计数符合设置。等待时间不证明光强已稳定。

## 6. 复核问题修复与复验记录

针对独立复核提出的 3 条非阻塞建议完成以下定向修复：

1. `firmware_v6_8/sim/tb_paf8_core.sv:134`：`reject68` 参数 `input byte ret_axis` 改为无符号 `input reg [7:0] ret_axis`，消除 Vivado `xvlog` 有符号截断提示风险（同文件无其他有符号 `byte` 传 `255`）。
2. `ui/MainWindow.cpp:265`：摘要展示用户输入预热秒数改为 `seconds->text().trimmed()`，去除首尾空白。
3. `ui/TimingChart.cpp:112-114`：无电机模式（`hasMotor == false`）下底部摘要显示 `无电机模式`，不再显示 `每周期 X STEP`。
4. `tests/UiSelfTest.cpp`：补充 `v6.7` 无电机拦截的 UI 级自动化断言（点击“开始运行”后保持 `ConnectedIdle`、零 `0x21 CONFIG` 下发、`statusBox`/`lblPhase`/日志均提示需 `PAF8 v6.8` 与 `BOOT.bin`）、无电机时序提示断言、预热输入去空白断言，并在 `--screenshot` 中新增 `ui_v67_blocked.png`。

**复验结果（本机离线，未运行 Vivado 或实板测试）**

- 最新部署产物：`bin/PAimage_FPGA_Minimal.exe`，`615078` 字节，SHA-256 为 `4FC9BEF77B150BCF582E5A78B1055AFD6B59EDD1E97036EB94B7E6383C9ADB42`。
- `tools/check_firmware.ps1`：`E10 static PASS (7 RTL, 8 benches, FSBL SHA256=E69BC124D76F6EEECAEBD1FF6A5FB354576F41937571D61B0C6458762A8EB569)`，退出码 `0`。
- Windows PowerShell 5.1（`cmd /c build.cmd -Test`）：`-Wall -Wextra -Werror` 零警告增量编译 4/4，`paf8_core_tests exit=0`，`--test-ui exit=0`（含 `A01 A07 E03 E07 E08 PASS`、`E09 A08 PASS`、`T01–T10 PASS`），总退出码 `0`。
- PowerShell 7（`pwsh -NoProfile -File .\tools\build.ps1 -Test`）：重新部署并实跑全部核心与 UI 回归，`paf8_core_tests exit=0`，`--test-ui exit=0`，总退出码 `0`。
- 离线截图（`%TEMP%\paimage_fpga_v2_3_shots`，退出码 `0`，共 15 张）：目视核对 `ui_no_motor.png` 底部已显示 `有限运行 5 周期 · 无电机模式 · 密集脉冲以色带显示，放大可查看边沿。`；新增 `ui_v67_blocked.png` 清晰显示 `PAF8 v6.7` 拦截提示、零板端计数、`FPGA · 空闲` 与完整底部/日志文案，无裁切。
- 隔离性复核：主工作树 `v1-baseline` 干净；旧版 `PAimage_FPGA.exe` 为 `1360351` 字节（SHA-256 `70D95D3330A3C1DEFB87A83D7A10C48E711CBDF3122CB7FC90CCDC34452F00D9`）完好；上层 `src/`、`tests/` 与旧 `fpga_control/src/` 零改动。

## 7. 触发输出驱动电流升级记录（8 mA → 16 mA）

- **改动背景**：实测触发输出在带载条件下高电平偏低（约 2 V），存在后端接收设备触发判别裕量不足风险。经核实 `Z:\scz\正点原子\下位机\PAF8_v6.7_20261210\release\pins.rpt`，所有输出口均位于 XC7Z010 HR Bank 34 / 35（`LVCMOS33`），此前被 XDC 约束为 `DRIVE 8`。
- **具体改动**：
  1. `firmware_v6_8/constraints/paf8_top.xdc`：将外部触发与方向输出 `pulse_out[*]`、`motor_dir[*]` 拆分提升至 `DRIVE 16`（保持 `SLEW SLOW` 抑制线缆振铃）；板载信号 `uart_txd`、`led[*]`、`switch_addr[*]`、`laser_alarm`、`beep` 维持 `DRIVE 8` / `SLEW SLOW`。
  2. `tools/check_firmware.ps1`：新增 XDC `DRIVE 16` / `SLEW SLOW` 静态断言。
  3. `firmware_v6_8/README.md` 与 `firmware_v6_8/BUILD_AND_FLASH.md`：同步记录本次驱动电流变更及 Vivado 综合后 `release/pins.rpt` 核对项。
- **验证状态与电气边界**：
  - 本机仅更新 XDC 约束并通过 `tools/check_firmware.ps1` 静态校验；**必须随 `PAF8 v6.8` 在 Vivado 重新综合生成 `.bit` 与 `BOOT.bin` 并替换 SD 卡镜像后方可生效**。
  - **电气边界提醒**：HR Bank `VCCO = 3.3 V`，空载高电平上限为 3.3 V；`16 mA` 可显著降低输出内阻并抬升带载高电平，但若后端为 50 Ω 端接或要求 5 V TTL 触发，仍建议在 J3 出口外加 3.3 V → 5 V 线驱动/电平转换缓冲器，并在烧卡后用示波器实测带载高电平与过冲。

## 8. v6.8 独立互操作工具与拷贝包

本轮从 `refactor/minimal@a9c9714` 继续，保留 8def253 的复核修订和 a9c9714 的驱动约束。源码与工作流提交为 `790712df1c3b3edb5aea7795e255fe210788e5f8`。本节取代此前关于外部 host_interop 工程、旧配置和专项输入的依赖说明。

### 交付与运行

- [互操作源码](firmware_v6_8/host_interop/host_interop.cpp) 包括本地多轴帧编译器、扫描与同步参考模型。首次握手和串口故障恢复均校验完整 14 字节 CAPS，要求 PAF8 6.8、50 MHz、映射 1、8 路脉冲、3 路方向、flags FF。额外核对帧长度、校验和、ACK、UART 帧错误、DONE 计数及 STOP 后状态。桌面程序仍兼容 6.7 和 6.8。
- [构建脚本](firmware_v6_8/scripts/build_host_interop.ps1) 支持 MinGW-w64 和 MSVC。源码与脚本提交到 Git，生成的 EXE、清单、ZIP 放在固件 build 目录并忽略。仅从 Git 取源码时先在有 C++17 编译器的开发机运行 [package.ps1](firmware_v6_8/scripts/package.ps1)。
- 此次生成的 [Windows x64 拷贝包](firmware_v6_8/build/PAF8_v6_8_Windows.zip) 含 47 个文件，710287 字节，SHA-256 为 `218F88441B86AD80FB71D9C08859A8C62B087283F879FCA08CA4E9D21C5CBF06`。解压后进入 firmware_v6_8，执行 `.\scripts\run_all.ps1`。可传 -VivadoBin 指定安装目录。也可直接复制整个固件目录，保留 build/host_interop/Release 中的 EXE 和 SHA-256 清单。
- [完整流程](firmware_v6_8/BUILD_AND_FLASH.md) 依次运行 8 个 RTL 测试台、实现、布线后 UART 功能仿真、bootgen。Node.js 用于额外分区校验，缺少时提示待校验。镜像目标为 persistent/BOOT.bin，不执行硬件写入。

### 本机实跑

| 检查 | 结果 |
|---|---|
| 工具构建 | MinGW-w64 GCC 13.1.0，C++17，-Wall -Wextra -Werror，退出 0，零警告。静态链接 C++ 运行库，objdump 仅列 KERNEL32.dll 和 msvcrt.dll。EXE 为 1236992 字节，SHA-256 为 `DD44AB401F38DB90FAA652ECCC1CF7EC44925C58ADCAB5BF9D868A02A8F3A85A`。 |
| 独立副本 | 从 ZIP 解压，PATH 仅保留 Windows 和 System32，确认找不到 g++、cl。Windows PowerShell 5.1 与 pwsh 7 均复用清单通过 [自测](firmware_v6_8/scripts/test_host_interop.ps1)，退出 0。再用副本源码指定 g++ 重建，退出 0，EXE SHA-256 一致。未实跑 MSVC。 |
| 向量 | 1064 个 HEX，含 nested 55 组、sync 164 组、激光专项 3 组及 UART。校验各组 CONFIG、MOTION 长度、命令和校验和。固定参数替代旧 GUI 与 INI，专项截止为 204000000、6000000、3000000 ticks。 |
| 合成回包 | 从 32768 拍 UART 参考波形独立统计有效沿，Ch0–7 依次为 99、50、18、58、29、47、70、36。合成正确回包通过。逐字节改变 CAPS、损坏校验和、恢复时回报 6.7、截短 STOP 状态和改错 DONE 计数，共 18 例均拒绝。这些数据没有作为实际 RTL 回包。 |
| 静态与隔离 | 8 个 PowerShell 脚本通过语法检查，E10 static PASS，FSBL 哈希同第 2 节。仅修改本工作树 firmware_v6_8 和本回执。上层 src、tests 及 Z 盘只读，旧 fpga_control/src 和旧 INI 未读写。主工作树 v1-baseline 干净，旧 EXE 哈希同第 4 节。 |

**待执行**　本机无 Vivado 和 bootgen。全部 RTL 仿真、实际 UART 回包互验、综合实现、16 mA 管脚报告、门级功能仿真、BOOT.bin 生成及分区校验、SD 卡更新和 A09 实机验证仍待执行。离线工具自测不能替代这些结果。
