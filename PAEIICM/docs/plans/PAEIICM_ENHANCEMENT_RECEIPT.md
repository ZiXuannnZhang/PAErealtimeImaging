# PAEIICM 功能改进执行回执

本轮在 `control/paeiicm` 上完成九项改动，基线为 `c4330887116a8883af67c76815f26f92ec0b49c2`（`paeiicm/v1.0.0`）。保留版本 1.0.0 与现有固件，不打标、不推送。两种 PowerShell 的提交前离线回归均退出 0。

**[最终提交和产物核验附件](../../bin/PAEIICM_ENHANCEMENT_FINAL.md)** 随本地产物保存，含最终 Git 状态、完整提交 SHA、提交后重跑输出、字节数和 SHA-256。也可在本地执行 `git notes show HEAD` 查看。提交哈希取决于回执内容，程序又嵌入提交哈希，因此将提交后才能得到的值附在该提交的 Git note 中。

## 实施与验证

下表文件均相对 `PAEIICM/`。每行的“双壳”指下节列出的两条完整命令。串口测试只做系统枚举和仿真，UI 测试只用临时沙盒配置。固件检查仅覆盖静态内容。

| 计划项 | 实际改动与文件行号 | 离线测试命令与原始关键输出 | 待实机核验项 |
| --- | --- | --- | --- |
| C1 | `CMakeLists.txt:57` 仅增加 setupapi、advapi32。`core/SerialTransport.cpp:63–201` 枚举、UTF-8、排序及整串校验。`ui/PortComboBox.cpp:6–98` 分离显示和播报，保留选区。`ui/MainWindow.cpp:211–231,260–282` 统一入口、设备通知。`resources/styles.qss:37–42` 下拉样式 | 双壳，`tests/CoreTests.cpp:924`、`tests/UiSelfTest.cpp:481`，`C1 popup + debounce COM9=1, errors and viewport PASS` | 待实机核验 USB 插拔、友好名、日志次数及恢复原口 STOP |
| C2 | `core/Paf8Protocol.h:31`、`core/Paf8Protocol.cpp:115–131` 使用启用 CLK 最早首沿和整数 ticks。`ui/MainWindow.cpp:372–395` 区分实际等待、B 和对齐进位。`PROJECT_STATUS.md:33`、`README.md:74` 同步定义 | 双壳，`tests/CoreTests.cpp:779–922`，`A1-A8 CLK PASS`，`CONFIG delay_lo=705037704/705037704 delay_hi=1/1` | 待实机核验 A2、A4 示波器波形，详见下文 |
| P1-1 | `core/FpgaController.h:56,70–74`、`core/FpgaController.cpp:38,294,335` 持锁发布版本号。`ui/MainWindow.cpp:442–460` 静默时复用快照，运行计时节流 | 双壳，`tests/CoreTests.cpp:961`、`tests/UiSelfTest.cpp:555`，`P1-1 P1-4 PASS`，`idle snapshots=0` | 待实机核验长时间轮询时的状态更新 |
| P1-2 | `ui/MainWindow.cpp:276–356` 拆分错误、100 ms 防抖与立即提交。`ui/MotorParamPanel.cpp:28` 方向即时生效。`ui/TimingChart.cpp:13,57` 同计划保视口 | 双壳，`tests/UiSelfTest.cpp:450,481,555`，`E09 A08 PASS`，`T02 PASS manual=12 wire_width=700 save_failure_blocked` | 表单、保存失败与迁移门控已离线覆盖 |
| P1-3 | `ui/TimingChart.cpp:404–448` 合并色带及水平段，批量绘线。色带按原 1.6 px 方帽画笔补偿边界 | 双壳，`tests/UiSelfTest.cpp:747`，`P1-3 dense pixels PASS`。全密集 800 → 2，交替 601 → 2，统计仅计密集波形绘制 | 固定尺寸离屏像素已核对，耗时仅代表本机 |
| P1-4 | `core/FpgaController.cpp:51,95,384–392` 清除旧轮数据，START ACK 后发布摘要。`ui/MainWindow.cpp:284–305` 校验失败滚动。`ui/RunStatusPage.cpp:39–62,74–99,132–143` 四列计数、正式窗口计时 | 双壳，`tests/CoreTests.cpp:121,406,654`、`tests/UiSelfTest.cpp:555–683`，`F02 PASS`，`F01 F03 PASS 412 -> 421 IDLE` | 待实机核验 DONE、STOP 末帧和接管显示 |
| P2-5 | `ui/TimingChart.cpp:88–148,199–229,460–472` 整数映射、精细读数和三种跳转 | 双壳，`tests/UiSelfTest.cpp:685`，`P2-5 64-bit jumps, cursor, menu PASS` | 纯 UI，离屏覆盖至 INT64_MAX 附近 |
| P2-6 | `core/SerialTransport.h:25–36`、`core/SerialTransport.cpp:222–270` 仅缓存设置成功的超时，保留总截止与取消 | 双壳，`tests/CoreTests.cpp:924–959`，`C1 P2-6 PASS` | 待实机核验驱动读超时、拔线恢复 |
| P2-7 | `ui/ChannelTable.cpp:65–78,96–139`、`ui/MainWindow.cpp:307–337` 联动周期、STEP 间隔、宽度、Q 绝对首沿，先加后取整 | 双壳，`tests/UiSelfTest.cpp:579–602`，`P1-1 idle snapshots=0, non-fast debounce, phase, scroll, plan, P2-7 PASS` | 纯 UI，已覆盖半 tick 相加和负相对偏移 |

## 双壳原始输出摘录

两轮按顺序使用同一 Release 构建目录，保留 `-Wall -Wextra -Werror`。以下为提交前输出，因此版本串带有基线和 dirty。最终版本串以附件为准。绘图模式 0–4 依次为高有效、低有效、交替跳变、边界与末脉冲后空白、分组间隙。

```text
cmd /c build.cmd -Test
F08 static PASS (BUZZER_MODE, 30 ms, alert priority, benches)
E10 static PASS (7 RTL, 8 benches, FSBL SHA256=E69BC124D76F6EEECAEBD1FF6A5FB354576F41937571D61B0C6458762A8EB569)
F02 PASS
C1 P2-6 PASS
P1-1 P1-4 PASS
A1-A8 CLK PASS
paf8_core_tests exit=0
Version check: PAEIICM v1.0.0 (git=c433088-dirty, firmware=PAF8 v6.8, exe=PAEIICM_v_1_0_0.exe)
dense mode=0 10 frames ns=1756800 drawCallCount=2 bandRectCount=1 lineCount=1 original=800
dense mode=1 10 frames ns=1988300 drawCallCount=2 bandRectCount=1 lineCount=1 original=800
dense mode=2 10 frames ns=2028500 drawCallCount=2 bandRectCount=1 lineCount=200 original=601
dense mode=3 10 frames ns=1873500 drawCallCount=1 bandRectCount=0 lineCount=4 original=402
dense mode=4 10 frames ns=3037300 drawCallCount=58 bandRectCount=57 lineCount=287 original=686
P1-3 dense pixels PASS
P2-5 64-bit jumps, cursor, menu PASS
C1 popup + debounce COM9=1, errors and viewport PASS
P1-1 idle snapshots=0, non-fast debounce, phase, scroll, plan, P2-7 PASS
E09 A08 PASS
T02 PASS manual=12 wire_width=700 save_failure_blocked
--test-ui exit=0
```

```text
pwsh -NoProfile -File .\tools\build.ps1 -Test
F08 static PASS (BUZZER_MODE, 30 ms, alert priority, benches)
E10 static PASS (7 RTL, 8 benches, FSBL SHA256=E69BC124D76F6EEECAEBD1FF6A5FB354576F41937571D61B0C6458762A8EB569)
F02 PASS
C1 P2-6 PASS
P1-1 P1-4 PASS
A1-A8 CLK PASS
paf8_core_tests exit=0
Version check: PAEIICM v1.0.0 (git=c433088-dirty, firmware=PAF8 v6.8, exe=PAEIICM_v_1_0_0.exe)
dense mode=0 10 frames ns=1802200 drawCallCount=2 bandRectCount=1 lineCount=1 original=800
dense mode=1 10 frames ns=1890300 drawCallCount=2 bandRectCount=1 lineCount=1 original=800
dense mode=2 10 frames ns=2183100 drawCallCount=2 bandRectCount=1 lineCount=200 original=601
dense mode=3 10 frames ns=2050200 drawCallCount=1 bandRectCount=0 lineCount=4 original=402
dense mode=4 10 frames ns=2300300 drawCallCount=58 bandRectCount=57 lineCount=287 original=686
P1-3 dense pixels PASS
P2-5 64-bit jumps, cursor, menu PASS
C1 popup + debounce COM9=1, errors and viewport PASS
P1-1 idle snapshots=0, non-fast debounce, phase, scroll, plan, P2-7 PASS
E09 A08 PASS
T02 PASS manual=12 wire_width=700 save_failure_blocked
--test-ui exit=0
```

## 待实机核验

- 实际插拔 FPGA 控制板，核对 COM 编号、芯片友好名和单次差集日志。运行中拔线后核对端口锁定，恢复原口并确认 STOP。
- A2 使用 20 Hz、W = 5 s、首 CLK = 0、STEP 和 DAQ 延迟各 100 μs。以首 CLK 有效沿触发，两路首沿预期均为 5.000100 s（250005000 ticks），B 为 5.000000 s。
- A4 仅启用 Laser 2，1 Hz、CLK 延迟 500 ms、W = 0.1 s，STEP 与 DAQ 为 10 Hz、各延迟 100 μs。两路首沿相对首 CLK 预期 0.100100 s，相对 FPGA 接受 START 预期 0.600100 s。保护逻辑含 0.5 s 容差，不能据此判定短预热精度。
- 记录示波器通道、极性、时基精度和实测偏差。主机 ACK 时间不能代替硬件零点，定时结束也不确认光强稳定。

## 复核 Minor 修复记录

在 `e87c725` 基础上追加一次本地修复提交（仍保持 `VERSION 1.0.0`、不打标、不推送）：
1. `ui/RunStatusPage.cpp:94`：连续运行计时改用 `std::max(0., -remaining)`，与有限运行分支一致并防御 `-0.0 s`。
2. `ui/MainWindow.cpp:262-263`：`nativeEvent` 增加 `msg` 非空防御判断。
3. 修正本回执 C1（`core/SerialTransport.cpp:63–201`、`ui/MainWindow.cpp:211–231,260–282`）与 P2-7（`ui/ChannelTable.cpp:65–78,96–139`）行号引用。
