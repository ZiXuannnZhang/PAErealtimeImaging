# PAERealtimeImaging 当前项目状态

## 2026-12-28 多卡同步准入加固、40 Hz 突发恢复与退出死锁修复（V4.1–V4.3.1）

- **分支与提交**：开发分支 `codex/fpga-ui-layout-polish-20261221-212645`，在 `a6ea5df` 之上提交 `6793171a1e4c9ea2ec9dbc03915301df1de0a41f`（55 文件，`+6457 / -135`），已快进推送至 `origin/codex/fpga-ui-layout-polish-20261221-212645`（`135c2f4..6793171`）；版本号保持 `v1.1.0`，`release/v1.1.0` 与 `origin/main` 暂未推进。
- **核心改动**：
  1. **多卡失步检测与有界准入（V4.1–V4.2）**：新增 `CardSequenceSkew.{h,cpp}`、`SyncAdmission.{h,cpp}` 并联动 `HostOutput`、`PhysicalRoundNormalizer`、`FileSaver`、`AutoSaveRoundCoordinator`、`RawSaveAudit`、`MainWindow` 等模块，实时识别中途停止等引发的跨卡 `triggerSeq` 偏置，确认失步后进入状态 `3` 单向拦截错位合流并保留原始排查证据；引入 4.5 ms 边界保护与重频校验，确保 ≤ 40 Hz 稳态零误杀。
  2. **PAF8 DAQ 停机脉冲防截断（V4.1，`PAEIICM/`）**：`paf8_channel.sv` / `paf8_core.sv` 仅对 DAQ 通道（`g==7`）启用 `FINISH_PULSE_ON_STOP=1'b1`，正常 `STOP` 时补完当前高电平（`FAULT` 仍立即 `hard_stop`），配套 `tb_paf8_core.sv` / `tb_paf8_nested.sv` 仿真；上位机 `FpgaController` / `SerialTransport` 新增 `exchangeWithTimeout` 与 `STOP` 排空忙等待（详见 `PAEIICM/PROJECT_STATUS.md`）。
  3. **40 Hz 突发微抖动缺块修复（V4.3）**：`SyncAdmission` 增加频率自适应准入预算 `admissionBudgetNs(t) = max(4*t, min(8*t, 200 ms))`（40 Hz 预算 200 ms）与同轮严格 `Proof` 位置链桥接；现场 2400 触发突发回放由 V4.2 的 199/200 恢复至 200/200 完整块（`v4_3_r11` 1433/1433，失步样本 `9bbf0767` 7197/7197 仍零误放行）。
  4. **生产异常退出死锁修复（V4.3.1）**：`ScanReport.{h,cpp}` 新增惰性保护的 `requestShutdownReports()` 与幂等有限等待 `shutdownReports(timeoutMs)`，通过独立 `joinMutex`（恒在 `mutex` 之外）与锁内原子 `snapshotRequested` 消除 `.unsettled` 重复落盘；`Service` 改为进程生命周期单例并注册 `qAddPostRoutine` 在 Qt 日志系统销毁前回收工作线程，彻底消除 Windows CRT `atexit` `~Service()` `thread.join()` 与 `QLoggingCategory::defaultCategory()` 互锁；`MainWindow::finishWindowClose()` 5 秒超时后立即调用 `requestShutdownReports()`，`main.cpp` 在 `DiagnosticRecorder::shutdown()` 前显式 `shutdownReports(3000)` 并在 `#ifdef _WIN32` 下调用 `qInstallMessageHandler(nullptr)`。
- **离线验证与独立复核（隔离构建 `build/v4_3_1-tests` 与 `build/v4_3_1-app`）**：
  - `scan_report_shutdown_test`（新增，4 组父子进程硬超时用例）：修复前基线复现 Case 1 连续 10/10 超时挂死及 Case 3 `holdWriter` 退出挂死；修复后 Case 1 10/10 在 `107–517 ms` 退出码 `0`，Case 2/3 各仅生成 1 份 `format=2` 有效 `.unsettled` 且有限时间退出码 `0`，Case 4a/4b 均通过；
  - `filesaver_round_boundary_test` 单独 5 连跑 5/5 通过（`2364–3586 ms`）；
  - 全量串行回归（`-j 1`）：`build/v4_3_1-tests` **104/104 PASS**（`503.32 s`，含 `v4_3_r11` 1433/1433、`v4_2_boundary` 559/559、`v4_1_r01..r09`、`v4_*`、`scan_report_shutdown_test`），`build/v4_3_1-app` **61/61 PASS**（`354.09 s`，含 `mainwindow_png_shutdown_test`、`scan_return`、`v4_ui_*`）；
  - 独立复核复跑核心/UI 10 项关键用例 10/10 一次通过，并核验异机绿色包 `PAE_V4.3.1_Win64_1838c1c7.zip`（33 文件，SHA-256 `582eefee1e57bb44638b43d5e0c1adeb6424180a79d89acb316fc1b18ff451e8`，内嵌快照 `1838c1c7215c8d10bd411f4c042d006bff2532ae`）隔离 PATH Qt 探针与双增强 GPU 2 块自检全通过。
- **实机验证与剩余边界**：
  - 用户已使用 `PAE_V4.3.1_Win64_1838c1c7.zip` 完成联合采集卡与示波器实机测试，未发现阻塞点，本轮验收收尾。
  - 剩余边界：物理电机带载转向/复位与物理 Laser 1 / Laser 2 带载联调仍待后续挂机实测；`PAEIICM/firmware_v6_8/rtl/` 的 `FINISH_PULSE_ON_STOP` 改动已完成仿真，若需固化到板端需按 `PAEIICM/firmware_v6_8/BUILD_AND_FLASH.md` 重新综合并烧录。

## 2026-12-26 自动复位与仅 CLK 预热

基线 `70ef1ac`，初版源码和测试 `964eb6e`，收口修复源码和测试 `1ace08c`（`1ace08c6d54cced39ce9f8447391873ea7cfb8b4`）。仅本地分支 `codex/fpga-ui-layout-polish-20261221-212645` 验证，`v1.1.0` 与 `PAF8 v6.8` 保持不变，正式目录 `MC_410T_MultiCard/delivery/build/mingw_debug/bin` 未更新。隔离构建目录为 `MC_410T_MultiCard/delivery/build/auto-return-warmup-mingw_debug`（候选程序 `bin/PAimageReceiverDiagnostics_v_1_1_0.exe`）。原始日志保存在同级 `auto-return-evidence`，两档截图在隔离目录 `fpga-shots-100` 和 `fpga-shots-125`。

收口修复 `1ace08c` 闭环三项边界与测试问题：
1. **自动 `STOP` 落入 `Uncertain` 时单次点击立即恢复**：`FpgaControlWorkspace.cpp` 点击「停止运行」时仅在 `alreadyStopping && (st == S::Stopping || st == S::ConnectedIdle)` 下跳过冗余 `STOP`；若自动 `STOP` 因离线转入 `Uncertain` 且 `pollFpga()` 尚未清理 `cancelPendingStop`，首次点击即可发出恢复 `STOP` 退出 `Uncertain` 且不触发自动反向（`scan_return.inc` 新增定向回归）。
2. **`queueAutoReturnEvent` 跨线程指针安全**：`MainWindow.cpp` 改用 `QPointer<NetworkController>` 捕获 `source` 并以 `!source || source.data() != m_netController` 校验，与同文件 L2517 风格统一。
3. **`#50 paimage_start_overflow` 既有测试竞态**：`SocketReceiver.cpp:350` 在获取 `coreMutex_` 进入 `admitOrHold()` 前先执行 `ingress_.fetch_add(1)`，旧测试仅等待 `state.failedDiscard > 0 && receiver->ingress() >= sent` 会在第 9000 包完成 `StartFenceFailedDiscard` 前推进 `completeStart`；现改为等待 `state.overflow > 0 && state.failedDiscard >= sent && receiver->ingress() >= std::uint64_t(sent)`。

洁净工作树全量串行回归：`paimage_start_overflow` 10 连跑 **10/10 PASS**；`MC_410T_MultiCard/delivery/build/tests` 串行 **74/74 PASS**；隔离构建 `MC_410T_MultiCard/delivery/build/auto-return-warmup-mingw_debug` 串行 **59/59 PASS**（含 `scan_return` 新增 `Uncertain` 单击恢复用例与 100%/125% DPI 集成测试）。前序独立端核心、浅色 UI 与零 Qt 符号检查保持通过记录。

多采回放的两种 DONE / 超时顺序均保存 4400 条 A/B，计数边界 0 次，超时 1 次，主动 STOP 0 次，各退回 8800 STEP。计数边界后新增的 STEP 计入终值，3 步到停稳 5 步的用例退回 5 步。原运行先结算，反向不生成扫描报告。保护停机、人工取消、旧事件和复位预检失败均不自动反向。100% 和 125% 下复位行等高 30 逻辑像素，已目视复核。

预热 5 秒时单激光 10 / 20 Hz 模拟实发 CLK 与 Q 分别为 55 / 5、105 / 5。双激光 516 组覆盖无预热、整秒、两种相位、奇偶发数和连续中止重启。物理带载、示波器与光电探测仍待核验。

## 2026-12-26：前端精修 R2（本地提交，暂不更新正式构建）

- **分支与基线**：开发分支 `codex/fpga-ui-layout-polish-20261221-212645`，基于 `v1.1.0`（`135c2f4347b92249a7eb6481e80f2e975a06974e`），R2 源码与测试提交为 `37288c5596930e6901346ba50e008f0d2375d222`；仅本地提交、未推送，`release/v1.1.0` / `v1.1.0` / `origin/main` 保持不变，正式构建目录 `build/mingw_debug/bin` 暂不更新。
- **改动范围（5 个产品文件 + 1 个集成测试，不涉及版本/INI/构建/核心状态机）**：
  - **预热行四阶态（`FpgaControlWorkspace.cpp`、`styles.qss`）**：按逻辑门控 `waits = master && (daq || motorOn)` 扩展至 `level 0–3`（含 `isValid()` 缓存校验），新增 `level="3"` 无目标禁用态（`#5B6866` 底色、滑轨 `0.55` 局部透明度、标题满不透明 `#D5DEDC`、秒数槽 `#232A31`/`#39434D`/`#8E98A4`、单位 `#B4C0BE`）；运行锁定（`outputs` 禁用）保持 `level="2"` 且 `buzzer` 独立可用。
  - **时序预览三行紧凑通道列（`PAEIICM/ui/TimingChart.cpp`）**：仅 `Mode::Integrated` 收窄标签列至 `left=98`（绘图区精确 `+51px`），通道名（`#6CAEFF` 柔和蓝）/ 针脚（`Consolas`）/ 极性或电机方向三行居中绘制，使用独立局部字体不污染 `B` 标尺与悬停徽标，横轴刻度 `std::clamp` 防止左侵 `"时间 μs"`；`Mode::Standalone` 保持 `left=149` 原两行布局零回归。
  - **单电机反色滑块（`PAEIICM/ui/MotorParamPanel.cpp`）**：`DirectionCapsuleSwitch` 选中滑块改为低饱和反色银灰 `#BDC6D4` + 深炭粗字 `#151921`，禁用态不透明度 `0.48`，交互不变。
  - **开始监听蓝色常态（`styles.qss`）**：`QPushButton#btnStartListen:enabled` 迁入主动作蓝，保留 `[state="stopping"]:enabled` 珊瑚红、`:disabled` `#22262F` 及 `btnConnect[connState="connected"]:enabled` 绿色。
  - **左右两栏响应式布局与日志不压缩（`FpgaControlWorkspace.cpp`、`MainWindow.cpp`）**：左栏顶区固定「连接」+「运行」（含急停），`控制日志` 迁入 `paramScroll` 底部并设 `stretch(1)`；两张日志卡均垂直 `QSizePolicy::Fixed` + `112px` 文本框（全高度稳定 `189px` 绝不压缩）；`ParameterScrollArea` 与 `AcquisitionScrollArea` 视口变宽/变窄改边距后立即 `activate()` 严守 `244px` 卡宽；采集栏 `918px`、控制栏 `853px` 各自独立溢出，大/中屏双日志顶底差 `0px`，`1280×768` 默认顶视完整可见输出开关与单电机整卡且滚底可点击蜂鸣器、无效输入自动滚回错误行。
- **离线验证与独立复核（隔离构建 `build/r2-mingw_debug`，证据目录 `build/r2-review/`）**：
  - `build/tests` 串行 **74/74 PASS**（191.23 s）；
  - `build/r2-mingw_debug` 100%（`DPR=1`）串行 **57/57 PASS**（339.68 s，含 `fpga_mainwindow_integration_test` `V1–V12` 与 27 张截图）；
  - `build/r2-mingw_debug` 125%（`DPR=1.25`）`fpga_mainwindow_integration_test` **V1–V12 PASS**（26.90 s，27 张截图）；
  - `PAEIICM` 独立端新源码重建 `PAEIICM_v_1_1_0.exe`，`paf8_core_tests` 与浅色 `--test-ui`（T01–T10）均返回 `0`；
  - 独立复核全量代码、日志与 100%/125% 双轮截图通过（PASS）。
- **实机验证与边界**：用户已运行 `build/r2-mingw_debug/bin/PAimageReceiverDiagnostics_v_1_1_0.exe` 完成实机界面与交互目视检查并通过；物理电机与物理激光器带载测试仍待后续实机执行；正式构建目录 `build/mingw_debug/bin` 本轮暂不更新。

## 2026-12-26：v1.1.0 发布（前端视觉优化、目录精简与单源版本升级）

- **分支与版本**：`release/v1.1.0`（同步 `codex/fpga-ui-layout-polish-20261221-212645`，标签 `v1.1.0`，暂不推进 `origin/main`）。单源版本号由 `MC_410T_MultiCard/delivery/CMakeLists.txt` 升至 `1.1.0`，派生 `PAimageReceiverDiagnostics_v_1_1_0.exe` 与标题 `光声内窥实时成像系统 v1.1.0-<7位SHA>`。
- **本轮改动**：
  - **前端视觉与交互优化**：全局切换风格 1 静谧暗灰主题；6 处开关改纯 `QPainter` 胶囊开关（零 SVG 依赖）；输出开关与预热改方案 α 低饱和反色大底板（保留 `c.waitsForLaser()` 与输入框点击隔离）；「连接」卡片横向并排并与「网络控制」等宽等高；停止运行按钮空闲次级灰、运行珊瑚红、停止中禁用灰；顶部圆角统一蓝标签页；侧栏三页柔和暗色主题并保持原显示结构；底栏卡 1–4「累计部分」改回「丢失:」（仍绑定 `stats.triggersPartial`）；隐藏「刷新间隔」与「文件后缀」至 `PAimageReceiverDiagnostics.ini`（默认 `1` 与 `""`，限幅 `1–1000`）。
  - **内置实机默认 INI 模板**：新增 `MC_410T_MultiCard/delivery/resources/default_settings.ini` 并编入 `resources.qrc`，首次启动缺 INI 时由 `seedPaimageSettings()` 自动落盘（保留实机测试的采集/显示/环扫/FBP/滤波/录像/色标参数，清洗本机目录、临时后缀、窗口坐标与迁移时间戳）。
  - **目录精简与规范归档**：移除 `PALiveImagingSimSender/` 与 `RadiusCalibration/`；归档 `docs/scan-control-v3/` 作为最终扫描记录与「复位本轮」设计规范。
- **离线验证与回归**：
  - `build/tests` 串行 **74/74 PASS**（含更新后的 `card_status_formatting_test`）；
  - `build/mingw_debug` 串行 **57/57 PASS**，`fpga_mainwindow_integration_test` `V1–V12` 在 100% 与 125% 缩放均全通过；
  - `PAEIICM` 新源码重建 `PAEIICM_v_1_1_0.exe`，F08/E10/核心测试及浅色 `--test-ui` T01–T10 全通过；
  - 四卡 UDP 回环（40 Hz × 400 采集触发）：单通道与「平铺 + 环形实时成像 + 保存」下对比 `RefreshRate=10` vs `1`，最重组合场景 `RefreshRate=1` CPU `2.12%`、UI P95 `12.68 ms`（最大 `18.42 ms`）、STOP `3.14 ms`，四卡均为 `401/0` 零丢失。
- **实机验证与下一轮待办**：已完成实机目视确认与联合采集卡实机测试（未发现与预期不符）；电机与激光器尚未实机测试；`06-disabled` 场景下预热行禁用态背景亮度微调归入下一轮改动。

## 2026-12-23：测量期操作门控与保存收尾（实机候选）

- 基线 `58652f5db133f71140d15bf28048191733f0e4b1`。监听成功才可开测；确认 START 后只开放操作，不预勾。成像与保存独立；手动只能显式点击，自动与手动保持互斥，不会跨监听恢复。
- STOP 本地发送成功后清除成像与自动保存，手动/自动保存通过既有队列结算；未全数发送时保留当前测量与保存，可重试。旧会话已提交的终帧和已有录像仍归原目录，沿用既有截止时间，不妨碍下一次开测和保存。不更改 UDP 协议、原始帧/分卷格式、Count/Timeout、GPU 算法或 FPGA 固件。
- 两位独立复核通过。相同输入、相同开始保存序号下，156/156 个 A/B 原始分卷的相对路径、长度和 SHA-256 均与基线一致。其中 128 个涵盖两卡、手动/自动、计数/超时、合法迟到尾、缺片及写端积压；正常写入无失败、拒收或丢弃。真实 FBP 与本机回环重放 80 个触发、每块 4 个：末块提交前 STOP，两版均为 19 块/0 张完整终帧 PNG/2 个 MP4；提交后 STOP，两版均为 20 块/2 张完整 PNG/2 个 MP4。
- 保存/会话/录像单元回归 8/8；最终七项回归 7/7；门控、重听、PNG 退出等六项 Qt 集成验证通过。证据目录 `artifacts/measurement-gate-58652f5d-20261223/`。这些是本机离线结果，未操作现场硬件。

## 2026-12-23：f1e7fd01 三项实机反馈修复（本地候选）

- **方向**：电机 1 开启时仅 CONFIG 第 1 载荷字节的 bit0 调换（顺低、逆高）；关闭为 0。参数保留操作员选择的顺逆方向。提示及预览对应同一个编码；仅波形的预览可以不带 CONFIG。未更换固件或更改成像坐标。
- **成像开关**：参数窗关闭后根据编辑器及服务的实际状态计算可用性，不回放打开时的灰色状态。主动撤勾等停止完成；参数自动重启的等待阶段可撤销。与开始/停止测量无关。
- **逐卡显示**：常驻的「本轮完整」计完整交付到采集源出口的本卡帧，含已完整交付的起始控制帧；「累计部分」不是本轮计数。悬停另列本卡累计完整及共用的本轮可见/过滤数。沿用物理轮身份；迟到的旧卡不加到下一轮。这里的完整交付不是声称电机发出的每个物理脉冲都被采到。
- **本机验证**：八个协议、接收、保存及录像定向测试和九个原生窗口/离线重放测试通过；另跑独立控制程序的完整 `--test-ui`（包含五种无 CONFIG 的脉冲预览）、Release 方向协议 golden。经真实 SourceCore 组包得到可见 5 / 卡 A 完整 3、卡 B 完整 4；覆盖失败与成功 STOP、已结束两代的迟到帧、接收与归轮缓存过期的整帧重放。与 `f1e7fd01` 走相同输入对照：两轮×四通道，不同前缀、手动/自动、Count/Timeout 和一次卡数据缺前缀，72/72 个输出的归属、相对路径、字节数及 SHA-256 一致。没有改变 raw 保存、重建或录像协议。
- **验收范围**：本次两个独立复核均通过。未操作激光、电机或采集卡，现场偶发计数的实际触发顺序未捕获；待运行新包验证。构建及异机运行目录见 [HANDOFF](HANDOFF.md)。

## 整合发布分支：release/fpga-integration-v1.0.0（2026-12-21，UTC+8）

> 分支：`release/fpga-integration-v1.0.0`（从采集基线 `fa16bc8fa3b13678a85aadc46e194a0a6befd7f0` 分出，合入控制基线 `PAEIICM v1.1.0` `ada3c53946ecd8eb5a0540e88b6f78e7a0cccbc9`；未接入 `origin/main`）。分支治理见 [REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)，构建交付见 [BUILD_STANDARD.md](BUILD_STANDARD.md)，操作接力见 [HANDOFF.md](HANDOFF.md)。

### 1. 集成范围与提交链

- **基线合并与主整合**（`f65a15c` → `2aee218` → `73d87c4`）：以采集宿主 `MC_410T_MultiCard/delivery` 为主，直接复用 `PAEIICM/core` 纯 C++17 静态库 `paf8_core`（零 Qt 依赖），在宿主内集成独立的四区 FPGA 控制工作区与推拉侧面板、常驻停止入口、非模态环形成像参数弹窗、`MotorScanLinkage/DirControlMode` 迁移与首触发零竞态方向绑定、配对触发计数观察、按会话隔离诊断以及实时快照无死锁关窗；`73d87c4` 闭环独立复核检出的 4 项问题（`F-01` 预热提示解耦 `DirControlMode`、`M-01` 最小化自发 `Hide` 防误解锁、`M-02` 窄栏深色状态表与报错高亮、`M-03` 离屏截图不透明深色画布）。
- **单源 `v1.0.0` 版本化**（`b75cd204c27450753dbbdf797b9f77bc51e72714`）：以 `MC_410T_MultiCard/delivery/CMakeLists.txt` 中 `project(MC410T_Receiver VERSION 1.0.0)` 为唯一真相源，派生可执行文件名 `PAimageReceiverDiagnostics_v_1_0_0.exe`、主窗口标题 `光声内窥实时成像系统 v1.0.0-<7位SHA>[-dirty]` 与 `BuildIdentity.h` 版本宏；`POST_BUILD` 自动清理遗留无版本号 `PAimageReceiverDiagnostics.exe`；`PAimageReceiverDiagnostics.ini` 与 `%LOCALAPPDATA%\PAEIICM\config.json` 保持无版本号路径以支持跨版本无缝继承。
- **保护子树与文档收尾**：本轮文档收尾仅更新仓库一级目录文档，严格保持以下已验证源码/测试/固件子树不变，不重建二进制、不替换 `b75cd204` 的 BuildIdentity：
  - 已验证源码 / BuildIdentity：`b75cd204c27450753dbbdf797b9f77bc51e72714`（`PAIMAGE_TRACKED_DIRTY=false`）
  - `MC_410T_MultiCard` 子树：`e25625916dfb608fb604bc1e3a5f0281b62749a7`
  - `PAEIICM/core` 子树：`90da6f75b26edf4b444dea0010a96de2cc661aa2`（相对 `PAEIICM v1.1.0` 零改动）
  - `PAEIICM/firmware_v6_8` 子树：`ddf34fdede7813de9de1aa57b53e39d6eb0616d2`（相对 `PAEIICM v1.1.0` 零改动）

### 2. 软件验证与实机边界（严格四层区分）

- **源码与符号静态校验**：`PAEIICM/core` 与 `PAEIICM/firmware_v6_8` 树哈希零改动；`nm -C` 核验 `build/mingw_debug/libpaf8_core.a` 与 `build/tests/libpaf8_core.a` 均为 **0 个 Qt 符号**；本地交付目录 `artifacts/build-delivery/20261221-145210_b75cd204/bin`（38 文件，1,502,433,032 bytes）与原生 `build/mingw_debug/bin` 逐文件 SHA-256 100% 匹配，主程序 `PAimageReceiverDiagnostics_v_1_0_0.exe` SHA-256 为 `064f377d2996812f52fa6711ba62b6724b76e935e3c03b8aac2d5989182f4394`。
- **自动化构建与测试（均在 exact SHA `b75cd204` 上实跑）**：
  - `build_mingw_debug.cmd`（MinGW 13.1.0 / Qt 6.8.0 / Ninja / CUDA 12.8，洁净树完整 configure + build）：PASS；
  - `delivery/tests`（含 `paf8_core_tests`）：**71/71 PASS**（136.10s）；
  - `build/mingw_debug` 集成套件（43 项，含 `fpga_mainwindow_integration_test` `V1–V12`、`mainwindow_start_integration_test` 标题 `v1.0.0-b75cd20`、`mainwindow_png_shutdown_test` 真实子进程）：首次全量串行 **42/43 PASS**（`#13 mainwindow_policy_listen` 出现 1 次瞬态失败 `FAIL restart binds the existing reservation rather than allocating at START`），随后单独连续复跑 `--repeat until-fail:3` **3/3 PASS**（2.86s / 2.87s / 2.87s）；
  - `ring_svc_selftest.exe --synthetic 1 --id 14 --svc ImagingSvc.exe --no-save 1`：**PASS**（exit 0，2 rounds / 10 blocks，`mismatch=0`）；
  - 独立控制端 `PAEIICM_v_1_1_0.exe --test-ui`：**PASS**（exit 0）。
- **实机验证范围**：用户已在前序提交 `73d87c4c` 上完成“联合采集卡实机测试 + 示波器查看电机与激光器触发波形”（未发现阻塞点）。`b75cd204` 仅在其上增加 8 文件版本化改动，**尚未在实机运行**；物理电机带载联调、物理 Laser 1 / Laser 2 带载联调、Layer 2b `T_arr` 测量与全孔径八通道性能校准均保持 `UNVERIFIED`。
- **硬件根因归属**：额外 trigger 与前段解调坏点（`idx=1`）的底层硬件根因仍未证明。

---

## 45013a6 后续：修复真实轮策略采用与成像产物收尾

普通应用分别接收分轮策略和成像配置；源使用当前轮快照与最新值在首个 distinct、Count/Timeout 边界完成采用。包括只有 K 控制且有效计数为 0 的轮。关闭侧、旧迟到卡、A/B 保存回执沿旧轮身份，不随新策略改写。成像可在源轮未结束时提交有 FBP 覆盖证据的完整 PNG，优先保护旧轮的在途终图。两轨录像记录原始首尾时间、PTS 与 cutoff。用户报告的实机视频首段缺约一秒未作填补，待同机测试与时钟证据。

此处为本地实现和合成回环验证范围。基线 45013a6，实机行为对照 be82b62；未推送、未合并、未直接操作采集硬件。

> 实现分支更新时间：2026-12-16（UTC+8）。分支治理见 [REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)，构建交付见 [BUILD_STANDARD.md](BUILD_STANDARD.md)。

## 本地候选：原始测量与环形成像解耦（2026-12-16，UTC+8）

- 基线 `7f02b69f313db740fdd891406b1f644af2166cf7`；实现分支 `codex/raw-measurement-imaging-split-20261216`。按下“开始测量”只准备采集预设和下发原始 CONFIG/START；无需访问成像对话框、标定或 ImagingSvc。保留既有 `RingConfigDialog/Defaults` 参数键、A/B 文件格式和源侧同步分圈绑定；另记录精确采集预设的确认凭据。
- 每次 raw START 冻结预设总 A-line `A`、启用数 `C`、`L=A/C`、每轮控制数 `K`、Count/Timeout、监听槽顺序和实际采样。独立的有效触发数 `n` 不计入 `K`，不能把 `L` 当作实际圈长/完整性；Count 关闭时仍可采集/保存超额数据。普通成像 Apply、模式切换不修改后续采集。改变分圈/启动过滤须用“应用为下次采集预设”明确确认；“设为默认”对未确认或变更的采集预设需要确认，仅写下次启动使用的既有 INI。明确的旧线性配置保留原阈值和策略；缺少有效预设、通道字段不全或旧配置来源不明时，开始按钮在发 CONFIG 前提示确认。新成像视图偏好不覆盖旧线性来源证据，也不接管自动保存。
- 兼容的同数量通道换选和成像参数在撤勾、应用、重勾之后，由匹配服务就绪和下一源 `RoundStarted` 入场。取消恢复完整编辑草稿；成像订阅读取已接受快照，电机只更新方向与原点。前端克隆携实际使用的滤波系数版本；旧代、旧会话、已开始轮的后缀不会升级为新订阅。FBP 保持同实例 CONFIG/START 回执，不改 DAS 数学或接口。失配只拒绝成像，不修改原始目录、保存请求或自动换槽。
- 只有所有目标卡的 STOP 本地发送成功，主机才关闭输入；已入队的原始 A/B 由写线程排水并回执，已停会话不再由空闲轮询触发 Timeout。STOP 局部或全部发送失败时，主机保持同一会话、保存请求及原有录像；诊断区分逐卡本机发送结果，不伪造轮末。部分失败并不确认哪些实卡已停；采集中途关闭监听再启前，先确认或复位各卡，迟到的旧 UDP 没有设备会话号可供软件绝对识别。上一录像只能在截止前收到属于自身的终帧，不能靠迟到输出新开录像或换目录。
- Windows UDP 回环双判据：基线实际程序路径与候选均跑单/双卡、K=0/1/3、Count/Timeout、慢卡、重复和单包缺失。五个案例 64 份 A/B 文件逐字节相同，独立核对归属、列顺序、缺包填零与写回回执。快速续测时的旧目录差异仅由基线 STOP 后伪 Timeout 导致；候选没有这次目录分配。另一次两卡切槽回放逐样本校验 20 个 A/B 文件、每卡 41 对已写回，验证混合 STOP 发送期间的样本仍进入原请求；新轮用实际 FBP 得到 4/4 块并交付属于该轮的双波长录像终帧。单卡 7,500 点、K=1、40 Hz、2,000 个有效触发、10/块、40×40 网格的合成回放完成 200/200 块及两路 MP4。真实系统的扫描相位、设备停机和文件断电持久性仍未验证。参见 `MC_410T_MultiCard/delivery/tests/compare_raw_replay_oracle.py`。

## 上一候选：环形成像旁路与状态反馈（2026-12-16，UTC+8）

**范围**：隔离分支 `codex/ring-preview-status-20261214-fix`，基线 `b01e6e523d1a331c91313a44ffdfe6d91b7806ac`。实现 `f6e7e15`，拒绝样本来源与测试补正 `7be62b6dcb7aec369d2bacca8b7b543f9fabd64b`，`MC_410T_MultiCard` 子树 `424f03f490b79cf65c840fdfcb639816790cf38b`。随后仅调整测试 `3473d122e45f8b6787978e526d7fdc09775a9fee`，对应子树 `bc08e9777caad5a329b5c61cfff9ce5cc8e47eb5`，产品源码未变。本地源码候选，不是实机验收包。

### 现场能确认什么

同日四份 `b01e6e5` 运行日志中，`enqueueAttempts` 峰值分别为 2686、2000、2000、1772，均等于 `dropDisabled`，入队、`dropServiceNotReady` 和提交块均为 0。每次至少一轮服务在物理轮前已就绪。两份 `be82b62` 均为 2000 次入队、200 块提交并完成。因此不是单纯少刷预览，也不能用“所有轮都错过 Ready”解释。原始采集、保存与 GPU 利用率都不是旁路接纳证据。

操作者确认新版本也选了 CH1/CH2。旧日志只记启用数量，缺拒绝时的总开关、具体卡号和实际掩码；不能断言是选错通道、配置错位或某个提交单独导致。旧版回环中，先以 3-A/3-B 开测再把控件改成 1-A/1-B，应用（留待下次）和取消（旧版残留草稿）均可构造出“显示 1-A/1-B、实际仍 3-A/3-B，100/100 Disabled”。这是反例，不是现场通道设置的推断。旧版先以 1-A/1-B 正确开测的回环也能完成 200/200。

### 改动与复核

- 主面板和环形弹窗由同一服务进度更新。预览只更新图像缓存和原 PNG 序号，不再写块数；校时、换轮、未确认和不完整状态沿用原判定。没有放宽 START 回执、物理轮起点、顺序、闭合判据，未改采集协议、FBP 数学、DAS 或录像封口。
- “成像参数”按钮、编辑页和用户应用入口只看实时成像勾选状态，不再按视频或服务生命周期开例外。采集时长、A/B 延时等采集控件仍按原规则保护。撤勾后立即可编辑；服务释放中先保存请求，已开测时不重绑本次通道。取消恢复已接受的通道；准备测量时即使通道数量相同也核对具体选择。监听槽不匹配只提示，不自动换通道，不拦原始采集。
- `imaging_queue_snapshot` 每 2 秒记录旁路累计 `dropDisabled`，细分 `Global`（未启用）、`CardRange`（源槽超界）、`ChannelMask`（卡的 A/B 均未启用）、`Worker` 和 `Clear`（已入队后取消）。最近拒绝样本 `lastDisabled*` 保留拒绝瞬间的 `cardId/mask/enabled/serviceReady/measurementSession/roundGeneration`；样本和计数跨测量保留，不能把它归到快照顶部的当前会话。比较相邻快照增量。
- `channels` 区分控件草稿、已接受、控制器实际选择和当前监听槽；`feedMask` 是旁路选择。选择掩码低位起依次为 1-A、1-B、2-A、2-B 等；`observedSlotMask` 是本测量到达旁路的槽位集合，每卡一位，`cardId` 从 0 开始。监听槽是有序目标索引，不是 IP 尾号，也不保证通道存在有效信号。监听拓扑未知时不据此拒收。

### 软件验证与剩余边界

Windows、Qt 6.8、MinGW，真实离屏 MainWindow、UDP 回环和配套 ImagingSvc，CUDA 依赖沿用同基线配套构建。合成 7500 点、A/B 延时各 15000 ns、总 4000 A-line、双通道、每通道每块 10、K=1、禁 Count、超时 2 s、40×40 缩小重建网格。

- `f6e7e15` 同源工作树：成像先开、原始测量先开均通过 100 次输入。按 25 ms 绝对节拍发送完整轮，约 50.010 s，2000/2000 入队、200/200 提交并重建，主面板与弹窗一致；原始 A/B 文件长度和双路 MP4 非空通过，不等于逐帧视频完整或独立硬件相位验证。待用通道不同的反例保留全部原始输入且明确指出缺少的槽位。
- 另行构建的原生目标串行 11/11 通过：控制器、生命周期恢复、布局、终帧、迟到 ACK、录像、旁路、测量事务、生产缺口、HostOutput、轮次 UI。补正后重编的 `imaging_bypass_test` 验证旧会话拒绝不误标为新会话，另连续重复 12 轮通过。开发中早期一次仅 UI 的构建曾出现配置发送失败，原因未证实；上述同源 UI 默认测试随后通过。
- 主工程以清洁 `7be62b6` 重新配置（BuildIdentity 中 SHA 匹配，tracked dirty=false）。串行首轮 **7/8**：默认启动 49.62 s、正常输入 5.98 s、待用选择和同数量错槽 6.01 s、操作日志 0.23 s、视频迟到终帧 0.51 s、预览压力 1.63 s、PNG 关窗 34.74 s 通过。监听重启测试在已勾选时仍预期“设为默认”能写入，11.43 s 失败。仅修测试 `3473d12`：改为未勾选时保存缺失标定路径，勾选后再断言禁写，保留原有服务恢复、标定回退、原始与 PNG 校验。复编后单独重跑监听重启 17.18 s 通过。**八项分两次覆盖，不是同一轮全绿**；产品源码与 `7be62b6` 一致。
- 新增 `--ring-field`、`--ring-field --pending`；后者还注入同数量错槽控制器快照，核验下一次准备测量重新应用已确认选择。可另运行 `--ring-field --imaging-first` 或 `--ring-field --full`。按下方既有构建说明，在独立测试目录串行执行，各进程共用端口，不能并发。待使用现场原设备、原配置与原网格复测，检查每次是否有入队、提交、实际重建并留存新诊断记录。

## 上一候选：原始保存、录像、FBP 生命周期（2026-12-16，UTC+8）

本轮按指定分支 `codex/ring-preview-status-20261214` 自 `be82b62c4c8e8289d39dd4c4d376070b50caddf1` 线性推进。对照 `main` 为 `cb04e9fa15b2dbf36069d8043e79cc0bf749d647`，未接入、未重写历史。**这是软件回归候选，不是正式采集或硬件验收版本。** 不改 DAS 和 FBP 数学、共享内存布局、频率滤波、采集协议或激光相位资格。

- 原始数据（`0ad58be`、`8fd0b8f`）：保存请求在归一化顺序内挂接；真正新测量才重置轮次绑定。Count 切目录不等于立即关旧文件：逐卡末帧入队、该卡出现后续身份或等待达到截止时间后，才由同一个写线程依次封尾。按单卡收包进度等待 100 ms，收包进度停滞时在 200 ms 后的轮询封尾；更迟且身份已知的帧以 `_late` 分片隔离，不能标记为整轮连续写入。正常停测路径只在 STOP 发送成功后封本次接纳，不取消下一测量的保存设置；失败保留旧请求，并记接纳中断。STOP 不是硬件停机确认，队列空也不是写盘确认。
- 对账：在诊断事件 `paimage.save/raw_save_audit` 按请求 ID、采集段 ID、测量会话、轮次、卡号查 `expected/admitted/pairedConfirmed`，另看控制排除、源缺口、截断、拒绝、消费失败及分片。以 A/B 成对写入、刷新、关闭和回执为准，不承诺断电持久。中途挂接、非固定轮、分片、无已知预期或欠账都不能自证整轮；单次队列满告警后继续保存可写数据，后来的成功不抹掉已知损失。
- 录像（`3fbdd06`）：源侧旧轮 Count/Timeout 或输入上限启动有限收尾，最多再等匹配终帧 2 s；连续 8 s 无输入或单轮 15 min 封口；同轮关闭重开要等下一轮，不无限补冻结画面。双轮槽含正在封装的一轮；超限拒绝新轮并回报。界面分别显示重建和录像；`ring_video_saved` 仅表示声明的预览录像范围，不等于原始采集无损或每次预览均保留，另有 `ring_video_partial` / `ring_video_failed`。核对终帧、实际 PTS、两轨 Finalize、发布和暂存路径。3 s 关窗宽限超时是未确认，不保证临时文件可恢复。
- FBP（`1fdadb5`）：主程序和 ImagingSvc **必须配套**。只有本实例配置和 START 两道回执匹配、服务完成复位，才开放输入；配置预热与 START 的等待上限分别为 120 s 和 5 s，若配置接近 120 s 才返回，原配置计时器可能先到，仍拒绝接收，不会误报就绪。快照、清零或处理失败导致服务不可用时关闭接纳，致命消息即使丢失也由子进程退出兜底。人工重勾选后等下一物理轮；不以剩余后半轮发正常终帧。普通预览锁瞬时超时不是致命故障。软件覆盖、物理相位、预览输出、原始写入和视频封装分开报告。
- 回归增强（`70b68e9`）：旧监听重启断言把“旧终帧不能换屏”误等同于“服务不能报告重建完整”。现分别核对旧显示身份、零预览与零帧末计数、同会话同轮服务 2/2 证据及像素可解码的 PNG；恢复用例在回环合成数据进入真实服务后注入匹配的致命错误，检查本轮只续存 raw、下一轮实出 FBP/PNG。另核对慢卡跨 50 ms 和超过截止水位的实际 A/B 触发内容。
- 双人复审补正（`b394526`、`6dbbc84`）：停监听先冻结接收并保留最后的源观测，再封原始保存；在途装配和启动缓冲不能因停监听而从账中消失。视频编码异常只退役受影响的实例，旧轮拒绝重开，下一轮可重用原 recorder。即使后一轮已先显示，宽限内前一轮终帧仍可交给同一会话、同一实例，不能使 UI 倒退。源称末块但 FBP 未达完整条件时，普通预览锁 Timeout 只丢弃预览，必须报告不匹配并复位；真正失效的锁仍按故障处理。
- 测试注入补正（`b8f7ba2`）：`6dbbc84` 的恢复用例出现 `premature or duplicate FBP readiness`，原因是测试在准备阶段构造的提前 START 已消耗一次性丢包，真实 ACK 到达时反而通过。现在只在 Starting 阶段丢弃匹配的真实 ACK，分别检查旧消息、假消息、当前消息、超时、进程退出和输出，生产握手不放宽。

### 本轮证据与下一道门

源码与测试：`b8f7ba2bb5171ae5df028121eaf3af2ec4a04d69`，对应 `MC_410T_MultiCard` 子树 `7ecf4d902ebe0338895d0bd50af9454c48134af3`。文档提交不改变此子树。下列均为合成输入或故障注入，不能替代采集卡和光源验证。

- 便携：在 `b8f7ba2` 用 Debian GCC 14.2、C++17、`-O1 -fsanitize=undefined -fno-sanitize-recover=all` 重编运行 11/11 通过，无 UBSan 报警，构建残留 3 条既有未使用参数/局部变量和缩进警告。环形组块、UI 状态、FBP 结算、保存与生命周期证据、显示映射、分数延迟，加上 `paimage_core` 的采集、转换、控制、队列、物理归一化五项；其中有 879 组双轮控制前缀、12 组收包和 112 组 FBP 组件回放。这不是 Windows 线程或实际 GPU 验收。
- Windows：Qt 6.8 / MinGW，回环 UDP、真实 Media Foundation 编解码和本机 CUDA 合成输入。未更改算法或重编 CUDA 内核；旧 import lib 缺少所需符号，测试用匹配 DLL 重新生成导入库。构建期间工具链辅助进程受限，使用增量续编及单独部署 Qt 依赖；这不是异机部署验收。
  - `b8f7ba2`：控制器默认与 `--lifecycle-recovery` 串行通过（4.57 s、16.17 s）；测量事务、生产触发缺口及停监听、HostOutput、FileSaver、目录协调、Count 绑定均通过。其中 Count 绑定两次完整记录为 2.71 s 和 1.75 s，另一次被中断的重跑不计。
  - `b8f7ba2`：MainWindow 串行 6/6 通过：默认启动与重启 46.62 s、监听重启与 PNG 15.15 s、操作日志 0.30 s、迟到终帧 0.58 s、预览压力 1.78 s、PNG 关窗 31.35 s。
  - `6dbbc84`：`ring_fbp_service_test --two-channels` 和 `ring_video_recorder_test` 已通过；后续 `b8f7ba2` 仅修改控制器测试及其条件编译的故障注入。切到 `b8f7ba2` 后重跑这两个依赖未变的 `6dbbc84` 测试目标，双通道融合通过（0.98 s），录像程序退出码 0（15 组双轨解码及压力、异常恢复、迟到终帧）。控制器及主窗口在 `b8f7ba2` 重编。这是选定用例，不等于全套 CTest 通过。
  - 曾并行占用本机 IPC：控制器出现 `Address in use`，UI 默认启动也曾出现“环形成像配置发送失败”，后者没有单独证实根因。分开运行后上述两项均在 `b8f7ba2` 通过。
- 复跑入口：主工程开启 `BUILD_MAINWINDOW_START_TEST=ON`，构建配套 `ImagingSvc` 和 `mainwindow_start_integration_test`；另配置 `MC_410T_MultiCard/delivery/tests`，按构建规范指定本机 CUDA 依赖，确保测试副本中的服务和 DLL 匹配。各启动用例共享本机端口 5555、采集端口或映射名，请勿同时运行两个 CTest 或生产程序。分别在两处构建目录串行运行（先把 `$uiBuild`、`$testsBuild` 设为对应的构建目录；用 `ctest -N` 确认用例已注册）：

```powershell
ctest --test-dir "$uiBuild" --output-on-failure -j1 -R '^mainwindow_'
ctest --test-dir "$testsBuild" --output-on-failure -j1 -R '^(auto_save_round_coordinator|measurement_session_transaction|paimage_host_output|paimage_production_gap|filesaver_round_boundary|count_boundary_save_binding|ring_video_recorder|ring_fbp_service|ring_fbp_fusion_two_channel|ring_fbp_controller|ring_fbp_recovery|ring_lifecycle_evidence)_test$'
```

- 特殊用例：`--video-late-terminal` 用模拟控制器缓冲走真实 Qt 渲染和视频编码；`--listener-restart-png` 使用回环 UDP 配套真实服务，检查监听重启、原始文件与 PNG；`--lifecycle-recovery` 增设带测试宏的独立子进程，在真实共享内存 ACK 后注入快照失败并抑制致命报文，检查退出码 73 及随后生产服务重新启动。生产服务不提供故障注入开关。

**仍待设备核对**：实际单/多卡的 K=0、1、3 控制前缀、16 位回绕、换向、首扫描缺失、全部可见前缀之前的盲区，以及独立硬件轮标记和激光波长同步。没有这些证据就不能把软件相对顺序写成物理首触发已证。另待压力与长期运行、异机、真实断线、关窗、录像和原始尾迹对照；不能由软件回放断定旧设备“约 140 次刷新”的根因。后续交付须在准确目标提交重新 configure 与配套构建，按 [BUILD_STANDARD.md](BUILD_STANDARD.md) 核查 BuildIdentity、依赖和设备条件。

## 上一阶段：改进 FBP 逐流结算（2026-12-14，UTC+8）

`codex/ring-preview-status-20261214` 沿实际重建状态提交 `7bcab7175f498626bddcca9faea65a526ee38216` 和仅更新文档的 `e30583f234749ba20f31d6c9caea4c268c50c9ff` 线性推进。源码及测试 `130d711aa85da925b6ec54008ba5ef18e1251079`。以下定义取代本分支上一版 FBP 进度语义。未接入 `main`，未作正式构建或实机验收；DAS 算法暂缓，不据此判定原设备约 140 次刷新现象的根因。

### 复核再修：核对整个控制前缀

`f832206` 在三次控制触发按 65,001、65,000、65,002 到达且缺失首个有效触发 65,003 时，首控制推算恰好与错位数据吻合。补正 `70693de21ec2f9e92e72df7970c186265e3bf99c`：同会话、同轮、同卡所有控制槽必须齐全，并且每个槽的 `(触发序号 + 含当前槽的剩余控制数) mod 65536` 指向同一个首扫描序号。重复观察同槽同序号幂等；矛盾一经观测保留至本轮退出，按异常阻止后续追加和正常终帧。不全、序号域不一致或跳过槽位不签发完整，不能借用其他卡或上一轮的证据。不推断控制之前未观测到的整段缺失，不自动纠相；0 控制仍只验证相对顺序。

- Linux C++17 / UBSan：879 组双轮属性测试通过。780 组覆盖控制数 0、1、2、3、5 的所有排列，交叉单/双卡与正常、首个扫描触发缺失、头两次扫描触发互换；99 组逐卡逐槽检查缺控制、不一致序号域、已接纳首块后出现冲突。每例核对下轮恢复，重复标签不增加控制计数。该矩阵是组件证据，不是硬件协议证明。
- 另通过 12 组双轮收包、112 组 FBP 组件回放、10 个既有便携测试和两套复核探针（8 + 22 组）。三控制反例单/双卡均仍接收到 200 块，但 0 行追加、无完整和终帧资格；对应正常输入仍为 1,000 行/流。原生验收另加三控制交换与首缺组合，对照 0、1、3 控制正常轮，核对告警、原始数据与实际终帧文件。未作 Windows、Qt、CUDA 或硬件验收。

### 独立复核补正：控制序号锚与普通换轮

复核在 `5dba6b3` 复现：控制触发 65,000 已观测，各卡都缺 65,001，再输入 65,002 至 67,001（线序号按 16 位回绕）。旧判据从首个逻辑触发自建基准，仍会让 200 块通过。修复提交 `bdebb04a77204415078fd24f54bb583a890edff6` 只增加证据和状态处理，不平移数据、不自动更换波长、不改原始保存、计数上限或物理轮边界。

- **已观测矛盾**：归一化保留当前控制触发到扫描首位的距离，转换器按采集会话、轮次、卡号保存同计数域的控制锚；组块后各卡独立做 16 位相对核对，不比较不同卡的绝对偏移。缺首个有效触发时，从第一块起不进入 FBP 累积，不能报告完整或签发正常终帧。控制区之前不可见的缺失和硬件相位仍无法由此证明。
- **配置了控制但没有同卡同轮证据**：明确提示物理起点未确认，保留逐流处理与实时预览，软件上限仍排空末行，不签发完整或正常终帧；这不是已证丢帧。**配置为 0 控制**：按原相对顺序、软件覆盖和真实源末规则处理，保留正常终帧路径，界面注明仅相对顺序、物理起点未确认。进度字段 `relative_order_only`、`control_anchor_missing` 和 `order_fault` 分别记录上述证据，不是激光标记。
- 普通新轮开始时立即排队按当前轮状态重绘，不要求上一轮已关闸。换向目标轮若无首帧，已绑定的顺序异常、缺锚或标定回退优先于等待提示；不将旧轮告警搬到新轮。
- Linux C++17 / UBSan：10 个既有便携测试、112 组组件回放、新增 12 组双轮收包回放（单/双卡 × 0/1/3 个控制 × 有无首缺，含回绕）、独立计数域、缺锚、换轮与警示状态通过。另用复核回放仅调整预期值跑 22 组，首缺反例均为 200 个输入块、0 行追加、无完整/终帧资格。0 控制时首个可见位置之前的缺失仍不可判。该回放不是原生 GPU 或 PNG 保存验证。
- 原生待验：同版本主程序与服务配套构建，检查正常换轮后无新块时不滞留“完整”、方向切换无首帧时告警可见、过期回执隔离；用 0 控制/同卡控制丢失/控制在但首触发缺失三类输入分别核对 UI、诊断、实际 PNG 和丢弃记录。Qt 夹具已补，Windows / Qt / CUDA / 实机未运行。

### 现在如何读状态

- 进度按各启用通道、各波长成功追加的最少行数折算完整块，仅在相应双波长快照成功后记账，另列已处理的输入块、最少行数和待处理总行数。校时前缀和纯前瞻缓冲没有空白预览、没有重建额度。例：双通道共 4,000 行、块长每通道 10 触发，即 2,000 触发、200 块、每流 1,000 行。首块普通前瞻只输出 4 行/流，为 0 个完整块；未启用计数边界也在绝对第 200 块排空末行，不能靠补计数或再等一个触发。
- 软件完整要求各流恰好达到目标、无待处理或校时缓存、输入序列和通道/角度覆盖通过、触发相对顺序可验证、双波长快照成功。已知闸门值与配置矛盾时不报完整，超时不会自动消除矛盾。真实源末才可触发终帧资格；仅达成像上限不能伪造物理结束、终帧 PNG、换轮或自动保存。缺最后一块时可能继续留有待处理行，不补零、不倒推已完成。
- 多卡合流后按各卡控制锚（未配置控制时为首个可见逻辑位置）核对 16 位相对序列，含回绕；若不一致，从异常所在块起停止本轮 FBP 累积，保留原始采集路径。相对顺序不能验证物理激光相位、首个可见触发前的缺失或无序号证据的硬件错误；不自动翻转波长。软件位置已知的下游整块缺口可继续做部分重建，不准签发完整终帧。
- 进度记录 `ring_fbp_progress` 和服务端 `[RingFbpSettlement]` 可按 epoch、会话和物理轮追踪，包括逐通道行数、标定请求/实际文件、基础参数回退及原因、生效 FBP 配置 SHA-256（非文件哈希）、校时偏移、后端和异常顺序。晚到的同 epoch 结算按原身份记诊断，不改新轮 UI。进度非阻塞；重要回执仅单槽、最多 40 次轮询重试，可被更新的结算替代，非可靠归档协议。标定回退会在收到进度后显示；不能由文件名、PNG 或录像反推已标定。
- 两侧 FBP 清零均检查，任一失败停止成像并要求重新配置。普通非源末预览锁超时只跳过预览。界面拒绝奇数块长。录像队列保留两个图像轮槽；第三轮只暂存拒收元数据，后续接纳时归入本轮或在未接纳结束时报告 `video_round_queue_full`。原始写入回执有拒收、丢弃、失败、账目不平时提升诊断级别；拒收可能包含策略排除，不能一概判为丢帧。

### 证据与接力

- 云端 Linux GCC 14.2、C++17、UBSan：`ring_fbp_settlement_test` 112 组组件回放通过（计数开/关、归一化前后缺号、705/706 换序、角度偏移、1,999 尾缺口，交叉双方向、波长奇偶、中值开关、块长 2/10），含 16 位回绕；另测闸门冲突、前缀状态、双侧清零返回值组合和奇数块长。回放连接实际归一化、组块、CPU 流窗口、逐流账本和 UI 状态，不运行服务/GPU。
- 既有 `ring_round_ui_state_test`、`ring_block_assembler_test`、`imaging_bypass_test`、`ring_display_mapping_test`、`ring_fractional_delay_test`、`core_checks`、`conversion_checks`、`output_checks`、`physical_round_normalizer_test`、`control_checks` 全部通过。`git diff --check` 通过。另用替代图像及字符串类型提取录像收件状态机，验证容量归属，不是 Windows 编码验证。
- 下一步依 [BUILD_STANDARD.md](BUILD_STANDARD.md) 同步构建主程序与服务，在 Windows/Qt/CUDA 跑新增及既有服务、控制器、MainWindow 和录像测试。对照 staged/fused 两路径、校时开关、普通/源末、倒序与缺号、标定有效/降级，逐流检查行数并对比整圈像素参考；注入清零失败、锁超时和 IPC 背压，检查跨轮诊断、录像及原始回执。实机独立确认激光相位与源触发。尚未执行上述原生测试、未打包，未据此宣称消除硬件丢帧、绝对波长正确或性能提升。

## 实现分支：环形成像状态反馈（2026-12-14，UTC+8）

- 用户指定从 `cb6af6ae00c220e92eab2ac9a18dd861eec20ddf` 新开 `codex/ring-preview-status-20261214`，不接入 `main`。源码/测试提交：`c2c7a94aa5f9d5f9074100a6959ded8f27819706`；复核修正源码/测试提交：`eea051085c4fd6e2a73221b9db26f898fcb34b03`。未作实机验收。
- 状态栏改称「预览刷新」，仍计实际展示快照。仅在收到本轮真实成像输入闸门闭合事件后展示「本轮已达成像上限，预览保持」，不表示重建完整。保留现有终帧和错误处理；原始采集、重建、PNG、MP4 和预览传输/渲染策略不变。
- 验证：Linux GCC 14.2 编译并运行原有 `ring_round_ui_state_test`（含本次 200 块 / 140 次刷新、同轮闸门保持、换轮/停止和过期事件测试），通过；`git diff --check` 通过。新增 HostOutput 闸门事件检查，尚未运行 Windows 集成测试；未执行正式 Windows/CUDA 构建或硬件测试，未生成交付包。先前合成回放只说明现象可由预览合并产生，不证明实机根因或实际重建块完整。

- 独立复核发现测量停止时标签可能滞留，以及服务就绪后晚到的 UI 计数重置可能误清已接入轮次。修正为测量停止/准备后立即重绘、闸门事件受当前接入会话约束、重复启动 UI 重置保留已接入物理轮。更新后便携状态回归在 Linux GCC 14.2 通过；新增 Windows MainWindow 标签/排队更新断言和更新原有方向切换提示断言，未运行 Windows 测试。

- 复核另发现 Windows 集成测试共用常驻 MainWindow 和 ImagingBypass 时，合成测量 ID 倒退会被拒绝。测试专用修正 `75515612c07c4cf1a0db17b3e70ae65bd7a1aaa5` 将状态与电机验证统一使用单调会话序列，不改生产代码；已核对测试调用及拒绝条件，未运行 Windows 测试。

- **后续状态栏修订（2026-12-14）**：实现提交 `7bcab7175f498626bddcca9faea65a526ee38216` 将主状态改为 ImagingSvc 已成功累积且生成 GPU 快照的重建块数 / 服务端配置块数，不再展示 GUI 预览计数。保留预览诊断计数、原始采集、重建接受策略、终帧交付、PNG 和录像路径。
- 通过既有命令通道发送独立、非阻塞、约 4 Hz 的进度（首块、精确达到配置量、源终块额外报告），按传输 epoch + 测量会话 + 物理轮过滤。快照没显示不影响成功累积计数。由于 IPC 序号可从首个收到的块重基，组包也可能跳过缺失块，完整性另外核对每行软件角度/通道与配置的绝对位置和波长奇偶，并结合序列无缺口、准确配置数量；全部位置可独立证明软件覆盖，即便没有额外触发或源终块。已知闸门值如与配置不符，则不判为完整。不用软件角度推断硬件相位；角度不可区分或不一致时不确认为完整。
- 达闸门且不足时先报告正在重建；仅在成功累积到真实源终块后有短计数才报告缺块。仅有超时/丢失控制消息/尚未完成的队列不能证明缺块，超时无证据给出未确认。无新 drain/硬件协议。
- 验证：Linux GCC C++17 `ring_round_ui_state_test` 在 `-Wall -Wextra -Werror -fsanitize=undefined` 下通过，含 197→200、140 次预览、源终块短计数、超时/过期身份、两种方向与触发波长奇偶、几何/序号跳过。Git 差异检查通过。扩展了原生 MainWindow IPC→标签的集成用例，Windows/Qt/CUDA 构建、原生集成与实机均未运行，不是正式交付或硬件验收。

## 1. 当前结论

用户于 2026-12-03 使用 `光声内窥实时成像系统-0889454`（`0889454eb306520508fb74147aa15af76da38426`）完成实机测试，确认主窗口名称已按版本正确显示且双波长实时成像窗口同步放大功能正常，授权将实现分支 `codex/window-title-and-dual-sync-zoom-20261203` 普通快进接入远端 `main`；后续开发从最新 `origin/main` 开始。

本轮快进在当日稍早快进的 `c6f8bc1`（`60ee19f`，72 提交可靠性/日志/前端滤波基线）之上线性纳入 `0889454`（1 个实现提交），完成两项 UI/显示层改进：（1）主窗口标题统一收口为 `光声内窥实时成像系统-<head>`（由构建期 `PAIMAGE_GIT_SHA` 前 7 位自动替换，脏树追加 `-dirty`，空 SHA 回退 `unknown`）；（2）双波长实时成像窗口（`ImagingDisplayWindow`）默认开启 532nm / 1064nm 双向同步缩放与视图联动，并附右键「同步视图缩放」可勾选开关。实机确认限本轮及各阶段用户实际测试范围，八通道性能专项仍暂缓。

- 本轮以普通快进将实现分支接入 canonical `main`；接入前的远端 `main` 是 `60ee19fc78570a2f0dda88c60acd63ec5693ef93`，为 `0889454` 的直接祖先。此前 2026-12-03 已验收基线 `c6f8bc1`（`60ee19f`）、2026-11-07 已验收源码 `4c83ecf`（[验收记录](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md)）及 2026-11-04 已验收包 `1fb9478`（[验收记录](CODEX_REPORTS/main-acceptance-20261104/README.md)）保留历史追溯。
- 本轮验收发布分支：`codex/window-title-and-dual-sync-zoom-20261203`。验收子树 `MC_410T_MultiCard` 为 `4e4aa586199b6775a7d31d9adc06c4e7195c4c76`；文档收尾仅更新项目一级目录文档，严格保持该生产/测试子树不变。
- A/B/C/D、发现早退 A / count-boundary、2026-11-04、2026-11-07 及 2026-12-03 `c6f8bc1` / `0889454` 实机结论沿用各自已测范围。Layer 2b `T_arr` 未独立测量，发现早退 B 待决定，额外 trigger 的 FPGA/LabVIEW 精确来源与前段解调坏点（`idx=1`）的硬件/解调源头均未证明。

## 2. 当前 main 的核心生产实现

- **环形成像与多卡配对**：保留 START-admission、`PhysicalRoundNormalizer`、`RoundIdentity`、超时/保存隔离及前端链；提供同心圆折射精确核 FBP（融合/分段 GPU 预处理双路径、批量 GPU cuFFT STFT）与 DAS（可选 STFT），已移除可配置采样边界开关（`maskOutOfRange`）；多物理卡按物理轮次与逻辑触发序号有界配对并按物理通道升序组块；顺逆九点钟起步，电机仅联动 `direction` 且纯换向按下一物理轮生效、不重启成像服务；开启实时成像时锁定成像参数。
- **采集、保存与独立审核修复（R1–R8 及对抗审查）**：按采集卡隔离尾帧与 `_late` 封尾，同帧转换冻结元数据，Ring 输入所有权与共享内存映射生命期绑定，仅对有效采样载荷确认收齐，停写与前端线程回收有界；双通道原始保存按完整测量身份轮转、支持批次确认与部分建文件回滚、自动保存目录故障后对在途多卡尾帧完成排水与回执结算；终帧配对 PNG 经独立控制线程异步交付并与预览锁定隔离；原始采集启动不阻塞于 Ring 就绪。详见 [独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md)。
- **诊断存储、日志分级与标定旁车**：退役手动实验标记与集成系统抓包脚本；诊断目录支持磁盘字节配额、保留期清理与 MinGW `libz` 压缩导出，三类 trace / LoopLog 滚动窗口具备导出隔离与完整性判定。主页面日志框仅呈现操作结果及需要关注的异常/未确认事件，日常采集/成像/保存明细下沉至诊断记录；生产端默认暂停 `*.dat.jsonl` 标定旁车写入，同时保持原始 A/B 文件轮次边界与序号避让独立不变。详见 [日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)。
- **前端零相位滤波与前段坏点清理**：`FrontendFilter` 完成全窗零相位带通滤波及端点外推边界修正（`fc210b7`）；`FrontendPreprocessor` 在任一前端滤波路径启用时，对前端克隆副本头部短窗内的孤立解调坏点执行稳健检测与线性插值清理（`c6f8bc1`），滤波全部关闭时严格透传原始波形，`raw`/直存链路完全不受影响。
- **主窗口版本标识与双波长视图同步**：主窗口标题由 `MainWindow::formatWindowTitle` 统一按构建期 `PAIMAGE_GIT_SHA` / `PAIMAGE_TRACKED_DIRTY` 生成 `光声内窥实时成像系统-<7位SHA>`（不改 `BuildIdentity` 诊断字段）；双波长实时成像窗口（`ImagingDisplayWindow`）默认开启 532nm / 1064nm 双向同步缩放、拖拽平移、坐标轴范围编辑与还原视图，并在右键菜单提供「同步视图缩放」可勾选开关，两波长色标范围及全视野 `1600×1600` PNG 导出保持独立（`0889454`）。

## 3. 验收、构建身份与追溯

| 对象 | 身份 / 状态 |
| --- | --- |
| 已验收源码 / BuildIdentity | `0889454eb306520508fb74147aa15af76da38426` |
| 已验收 `MC_410T_MultiCard` 子树 | `4e4aa586199b6775a7d31d9adc06c4e7195c4c76` |
| 软件验证与独立复核 | `ring_display_render_test`（含双波长同步缩放/平移/轴编辑/开关/边界与既有掩膜/PNG 回归）、`mainwindow_start_integration_test` 5 组及独立隔离复核通过 |
| 实机结论 | 用户使用 `光声内窥实时成像系统-0889454` 完成实机测试，确认双波长同步放大功能正常、主窗口名称正确更改；限实际测试范围 |
| 追溯 | 任务规格 `origin/codex/task-docs:TASKS/主窗口标题版本化与双波长同步缩放_20261203-014500.md`（`dd758fc`）、[独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md)、[日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)、[2026-11-07 历史验收记录](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md) |

本次文档收尾不重标旧包，不重建二进制，也不归档新的本地交付 ZIP。历史 2026-12-03 基线 `c6f8bc1`、2026-11-07 验收包（`4c83ecf`）及 2026-11-04 验收包（`1fb9478`）继续保留原 BuildIdentity 追溯。八通道性能专项仍暂缓；既有 7 / 4007 继续作为现场观察而非协议常量。

## 4. 冻结语义

- RoundIdentity=(measurementSession, roundGeneration) 是 Normalizer/Ring/ImagingSvc/UI/save 的 ownership key。
- startupFilterTriggerCount=X 过滤前 X 个 new distinct physical trigger identities，多卡共享分类。
- disableCountBoundary=false：configured logical count 保持 CountBoundary/final 语义。
- disableCountBoundary=true：configured count 是成像 cap，raw/save 和前端信号按已接入规则继续到 timeout。
- active physical-idle timeout 由 20ms PAimage poll 链单一负责，partial-startup round 也可 timeout。
- TimeoutBoundary 顺序：同步 AutoSave binding → 捕获旧轮 presentation → Ring/CUDA reset/stale barrier；
  PNG disk write 可异步。旧 raw write 保持旧 generation。
- 不生成 synthetic partial Ring block，不修改 expectedBlocks，不强制 variable/early round completion。
- 缺失=triggersPartial，跳号数=missingTriggerCount，丢包=packetsDropped。
- full-trigger gap owner：SourceCore → Decision::TriggerGap → CardStats。
- same-session triggerSeq 大幅回退恢复阈值 256；small backstep 不 re-anchor。
- raw/save、frontend clone 和成像队列隔离；成像拒绝不算 UDP ingress loss，不改保存 ownership。
- `FrontendFilter` 保持纯通用零相位滤波器；前段孤立坏点清理仅在 `FrontendPreprocessor` 且前端滤波启用时作用于克隆副本，滤波关闭时严格透传，绝不修改 `raw` 或直存数据。
- 双波长实时成像视图同步仅作用于 `RingImageWidget` 显示视口；两波长色标范围、`BuildIdentity` 诊断字段与全视野 `1600×1600` PNG 导出保持严格独立。
- 7 / 4007 仍为现场观察与配置，不是协议常量；额外 trigger 与前段解调坏点的底层硬件来源均未证明。

## 5. 分支角色与下一步

新任务默认从 latest `origin/main` 新建任务分支。本轮实现发布分支为 `codex/window-title-and-dual-sync-zoom-20261203`；
前序 `codex/operator-log-raw-sidecar-20261119`（`60ee19f`）及 11-08 至 11-19 线性阶段分支均已完全包含于 `main` 祖先，所有远端历史 refs 保留。
分叉评审分支 `codex/save-ring-review-20261119`（`ac33de0`）已被后续修订线替代，仅保留追溯不隐式合入。
发现早退 B（本地绑定默认值和 tooltip）仍待决定；`codex/task-docs` 不是生产实现。
ring-zero-phase 仅作数值参考，DAS B-tier 继续停维护。Layer 2b `T_arr`、额外 trigger / 前段坏点硬件根因及全孔径八通道正式校准保留原验证边界。

## 6. 本地工作区与保留

本地旧 `main`（`d3054d51e19570a6ef38774b8a82326738dce53b`）有独有文档/开发配置提交，
与 canonical 链分叉，原样保留，不 reset/rebase、不隐式接入。
未跟踪文件和 frozen handoff 保持原样；原始数据、校准和硬件证据不随本轮源码推送。
旧 `_pending_delete` 的最终删除仅由用户执行。
