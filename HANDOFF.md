# HANDOFF — PAERealtimeImaging 当前接力入口

## 当前交接（2026-12-28）V4.1–V4.3.1 多卡同步准入、40 Hz 突发恢复与退出死锁修复（已实机通过并推送）

- **分支与最新源码提交**：`codex/fpga-ui-layout-polish-20261221-212645`（`6793171a1e4c9ea2ec9dbc03915301df1de0a41f`，已快进推送至 `origin/codex/fpga-ui-layout-polish-20261221-212645`，版本保持 `v1.1.0`）。
- **已验证交付与证据**：
  - 本轮软件回归：`MC_410T_MultiCard/delivery/build/v4_3_1-tests` 串行 **104/104 PASS**、`build/v4_3_1-app` 串行 **61/61 PASS**；完整验收日志位于 `build/v4_3_1-evidence/VERIFICATION_V4_3_1.md`（均在 `.gitignore` 内不入库）。
  - 异机实测包：`PAE_V4.3.1_Win64_1838c1c7.zip`（SHA-256 `582eefee1e57bb44638b43d5e0c1adeb6424180a79d89acb316fc1b18ff451e8`，位于工作树外部归档目录 `../v43_1-accept/`）。用户已使用该包完成联合采集卡与示波器实机测试，未发现阻塞点。
- **关键冻结契约（后续迭代不得破坏）**：
  1. **多卡失步锁定与 40 Hz 准入（`CardSequenceSkew` / `SyncAdmission`）**：`state=3` 确认失步后单向拦截错位合流，需复位采集卡恢复；`admissionBudgetNs(t)` 保留 `t <= 0` 保护及 40 Hz 下 200 ms 预算；`Proof` 仅限同轮严格位置链桥接，不可跨轮或绕过失步锁。
  2. **扫描报告退出链（`ScanReport` / `MainWindow` / `main.cpp`）**：禁止把 `Service` 改回在 CRT `atexit` 中执行 `thread.join()` 的局部静态析构对象；保持 `joinMutex` 恒在 `mutex` 之外、`g_service` 惰性保护、生产 `.unsettled` 落盘路径 `AppLocalDataLocation/diagnostics/scan` 与 `main.cpp` 退出顺序（`QThreadPool::waitForDone` → `shutdownReports(3000)` → `DiagnosticRecorder::shutdown` → `qInstallMessageHandler(nullptr)`）。
  3. **串行回归纪律**：`v4_3_1-tests` / `v4_3_1-app` 共用本机端口与 IPC 命名，复跑 `ctest` 须严格串行（`-j 1`）。
- **后续工作入口与边界**：
  - 后续开发可基于 `origin/codex/fpga-ui-layout-polish-20261221-212645` 最新提交继续演进，或按需整合至发布/主分支；
  - 物理电机带载与物理 Laser 1 / Laser 2 带载测试仍待后续挂机复核；若需在硬件板端启用 `PAEIICM/firmware_v6_8/rtl/` 新增的 DAQ 停机脉冲补完（`FINISH_PULSE_ON_STOP`），需另行综合并烧录固件。

## 历史交接（2026-12-26）自动复位与仅 CLK 预热

源码与回归提交：`964eb6e`（基于 `70ef1ac`）→ 收口修复 `1ace08c`（`Uncertain` 单击恢复 `STOP`、`queueAutoReturnEvent` 改用 `QPointer<NetworkController>`、`paimage_start_overflow` 溢出测试竞态修复）。洁净树串行回归：`paimage_start_overflow` 10/10、`build/tests` 74/74、`auto-return-warmup-mingw_debug` 59/59（含 `scan_return` 与 100%/125% DPI 集成测试）。运行候选使用 `MC_410T_MultiCard/delivery/build/auto-return-warmup-mingw_debug/bin/PAimageReceiverDiagnostics_v_1_1_0.exe` 和同目录配套运行库。正式 `build/mingw_debug/bin` 未更新。离线证据见 `MC_410T_MultiCard/delivery/build/auto-return-evidence`。

- 仅超时分圈的有限运行等待本圈边界和可信 DONE，不发 STOP。计数边界只用边界后发起的同次 STATUS 判别剩余 DAQ 周期。连续运行按有效边界停机。仅本次自动 STOP 经 IDLE 确认后允许反向。人工停止、断开、新启动、停测、停听或关窗先取消。关闭再开启不追溯。
- 日志中的「已提交」表示已交控制器预检，「已启动」表示收到反向 START ACK。只退实发 STEP 余额。自动开关不持久化，纯电机保留手动入口。
- 双端旧参数校验失败时先修正并离线检查，期间蜂鸣器也不覆盖配置。双激光按编译周期对齐，0.1 / 25.1 ms 样例预热 5 s 后 B 为 5.050 s。
- 待实机用示波器同步检查 J3-9、J3-13 的 CLK，J3-11、J3-15 的 Q 及 J3-21 的 DAQ。用光电探测确认预热无出光、正式首脉冲稳定和 1、2 交替。联合采集卡带载核验两种分圈模式的回位行程、速度与中途人工停止响应。

## 历史交接：前端精修 R2（2026-12-26，UTC+8）

当前工作分支：`codex/fpga-ui-layout-polish-20261221-212645`（在已发布 `v1.1.0` `135c2f4` 之上本地推进，R2 源码与测试提交 `37288c5`，未推送、未推进 `release/v1.1.0` 或 `origin/main`）。

1. **已完成范围与本地运行入口**：
   - 本轮仅修改 5 个前端产品文件（`FpgaControlWorkspace.cpp`、`MainWindow.cpp`、`styles.qss`、`TimingChart.cpp`、`MotorParamPanel.cpp`）与 1 个集成测试（`fpga_mainwindow_integration.inc`），未改版本号、默认 INI、构建脚本或采集/成像/保存核心状态机。
   - 已在隔离目录 `MC_410T_MultiCard/delivery/build/r2-mingw_debug/bin/PAimageReceiverDiagnostics_v_1_1_0.exe` 完成独立构建、双轮 100%/125% 自动化验收与本机实机运行目视确认（通过）。
   - **正式构建目录 `build/mingw_debug/bin` 本轮有意保持未更新**（仍为 `135c2f4` `v1.1.0` 产物及现用实机配置/日志），待后续开发节点统一重建与打包。
2. **当前剩余边界与下一步**：
   - 待实机带载验证：物理电机带载转向/复位与物理 Laser 1 / Laser 2 带载联调仍待后续实机执行；
   - 后续开发直接基于当前分支最新提交继续推进，详见 [PROJECT_STATUS.md](PROJECT_STATUS.md)。

## 当前发布接力：release/v1.1.0（2026-12-26，UTC+8）

发布分支：`release/v1.1.0`（开发分支 `codex/fpga-ui-layout-polish-20261221-212645`，标签 `v1.1.0`）。在 `MC_410T_MultiCard/delivery` 执行 `cmd /c build_mingw_debug.cmd` 生成主程序 `build/mingw_debug/bin/PAimageReceiverDiagnostics_v_1_1_0.exe`（`POST_BUILD` 自动清理遗留无版本号可执行文件），窗口标题为 `光声内窥实时成像系统 v1.1.0-<7位SHA>`。

1. **隐藏配置项与内置出厂默认 INI**：`刷新间隔` 与 `文件后缀` 已从前端隐藏并下沉至实际 EXE 同目录的 `PAimageReceiverDiagnostics.ini`（`DisplayParams/RefreshRate` 缺键默认 `1`，范围 `1–1000`；`SaveParams/FileSuffix` 缺键默认空串）。首次启动且同目录无 INI 时，程序自动从内置 `resources/default_settings.ini` 生成默认配置（已内置本轮实机测试的采集/显示/环扫/FBP/滤波/录像/色标默认参数；保存目录保持便携默认 `<运行目录>/data`，文件后缀默认空串）。修改配置请先退出程序、编辑 INI、再重启生效；已有 INI 保持原样不覆盖。
2. **目录精简与规范归档**：本分支已移除 `PALiveImagingSimSender/` 与 `RadiusCalibration/`；当圈扫描记录与「复位本轮」最终设计规范留存在 `docs/scan-control-v3/`。
3. **当前实机边界与下一轮待办**：
   - 已完成：本机视觉目视验收、联合采集卡实机测试（暂未发现与预期不符）；
   - 待实机验证：物理电机带载转向/复位与物理 Laser 1 / Laser 2 带载联调；
   - 下一轮微调待办：`06-disabled` 场景（总控开、预热已勾、DAQ 与 Motor1 双关）下 `warmupRow` 禁用态背景亮度区分优化。

## 测量期操作门控：下一次实机复测（2026-12-23）

运行本次包的 `bin/PAimageReceiverDiagnostics_v_1_0_0.exe`。包名取新提交的 8 位 SHA；窗口标题的 7 位 SHA 应与之相符，不能拿父提交 `58652f5d` 的包替代。完整构建/哈希/验收凭据在 `artifacts/build-delivery/<时间>_<8位SHA>/`，D 盘对外目录只含异机运行所需文件。

1. 未监听时不能开始测量；监听成功后开测。确认测量前，实时成像、自动保存、手动保存均不可开；确认后逐一尝试，只成像、只保存、两者同时。
2. 开始手动保存，切换自动保存；取消自动后，手动保存应仍须点击。在同一测量中跨实际 Count/Timeout 边界，检查各卡原始 A/B 序列、文件长度和圆周目录，再检查终帧 PNG 与双波长录像。
3. 正常 STOP 后立即重开测量、另选保存；上一组已取得的终帧不得写入新目录，也不得因正常停止报磁盘故障。关监听重开，任何保存或成像都不能自行恢复。若 STOP 指令本地未全发出，应保留原选择；界面并不证明硬件已经停转。
4. 部署到可写的 Windows x64 目录，保留相对插件目录和 `diagnostic-tools/`；除明确需要的现场标定/设置外，不要从旧包混拷 DLL、日志或自动生成的配置。

## 当前实机复测：原分支 f1e7fd01 的三个修复（2026-12-23）

分支：`codex/fpga-ui-layout-polish-20261221-212645`。基线 `f1e7fd01e67ffb6c94ac9960810669c18cba9760`，本轮只在此分支本地提交。重新 configure 后，主窗口标题末尾应为新提交的短 SHA；不要运行旧 `f1e7fd01` 包。项目内完整构建凭据放在 `artifacts/build-delivery/<时间>_<8位SHA>/`，外发运行目录为 `D:\zzx\data\realtimeImaging\PAERealtimeImaging_<8位SHA>_20261223\bin\`：打开 `PAimageReceiverDiagnostics_v_1_0_0.exe`。测试/回放工具、文档、日志及校验清单保留在项目侧，不用带到目标机。

1. 用已知物理参照分别选择电机 1 顺/逆：第一段应顺/逆，随后往返照旧；关闭电机不输出有效方向高电平。老预设无需重做，中文方向不变、本次输出电平改变。
2. 勾选→撤勾，可在服务释放期间/之后编辑合法成像参数。关窗后应能再勾并进入服务就绪；有自动重启等待时撤勾，不应重启。无需重开「开始测量」。
3. 同轮比较各卡的「本轮完整」、悬停的全局可见/起始过滤、控制器触发及落盘记录；不要把全局可见当成本卡完整。保存原始数据时核对两轮目录与各卡文件，尤其在弱丢包/部分帧时分别记下卡号和轮次。

## 当前整合发布分支接力：release/fpga-integration-v1.0.0（2026-12-21，UTC+8）

> 分支：`release/fpga-integration-v1.0.0`（采集基线 `fa16bc8` + 控制基线 `PAEIICM v1.1.0` `ada3c53`；已验证源码/BuildIdentity：`b75cd204c27450753dbbdf797b9f77bc51e72714`；未接入 `origin/main`）。完整状态与验证矩阵见 [PROJECT_STATUS.md](PROJECT_STATUS.md)，分支谱系见 [REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)，构建与依赖规范见 [BUILD_STANDARD.md](BUILD_STANDARD.md)。

1. **双端控制权与配置继承**：内置 FPGA 控制区通过 `paf8_core` 与 `PAF8 v6.8` 串口通信，控制运行与原始采集 / 环形成像各自独立，主界面与侧栏均保留常驻停止入口。程序升级时沿用无版本号的 `PAimageReceiverDiagnostics.ini` 与 `%LOCALAPPDATA%\PAEIICM\config.json`（首次启动在目标缺失时只读迁移旧路径配置，不改写旧文件）。`MotorScanLinkage/DirControlMode` 仅决定扫描方向来源，不屏蔽内置 FPGA 预热倒计时提示。
2. **构建与版本化产物**（本分支任务特定 override）：
   - 先确认已按 `BUILD_STANDARD.md` §8.4 构建本地 Ring CUDA（`cmd /c build_ring_fbp_cuda.cmd`），再在 `MC_410T_MultiCard/delivery` 执行 `cmd /c build_mingw_debug.cmd`（最终交付 commit 须完整 configure + build）。
   - 主程序产物名为 `PAimageReceiverDiagnostics_v_1_0_0.exe`（由 `CMakeLists.txt` `project(MC410T_Receiver VERSION 1.0.0)` 单源派生），主窗口标题为 `光声内窥实时成像系统 v1.0.0-<7位SHA>`，旧无版本号 `.exe` 由 `POST_BUILD` 自动清理。
   - 配套 `ImagingSvc.exe` 须与主程序同源构建；若后续修改源码后需生成新交付包，须在新 exact commit 上重新 configure + build 并记录新 BuildIdentity。
3. **软件复跑入口**（共享 UDP `8000/8080` 与 IPC 端口，请勿在实采期间或并发执行）：
   - `build/tests`（需在测试环境 `PATH` 加入 Qt/MinGW/ZeroMQ/CUDA DLL 并设 `QT_QPA_PLATFORM=offscreen`）：`ctest --test-dir MC_410T_MultiCard/delivery/build/tests --output-on-failure`（71 项，含 `paf8_core_tests`）；
   - `build/mingw_debug`（自包含部署，无需外部 Qt 环境变量）：`ctest --test-dir MC_410T_MultiCard/delivery/build/mingw_debug --output-on-failure`（43 项，含 `fpga_mainwindow_integration_test` `V1–V12`）；
   - 合成服务自检：`ring_svc_selftest.exe --synthetic 1 --id 14 --svc ImagingSvc.exe --no-save 1`（在临时目录执行，避免污染 `bin/`）；
   - 独立控制端自检：`PAEIICM/bin/PAEIICM_v_1_1_0.exe --test-ui`。
4. **实机待验边界**：`73d87c4c` 已通过采集卡联调与示波器触发波形检查；下一步建议在实机核验 `b75cd204`（`PAimageReceiverDiagnostics_v_1_0_0.exe`）启动/标题/配置继承，以及物理电机带载转向步距与物理 Laser 1 / Laser 2 带载光强稳定时间。本轮文档收尾不改 `MC_410T_MultiCard` 与 `PAEIICM` 子树，不重建二进制。

---

## 当前候选验收（45013a6 → 分轮采用与保存修复）

- 使用配套主程序与 ImagingSvc。在同一次测量下分别验证：首触发前应用、轮内应用后到下一真实边界、以及禁 Count 且超时为 0 时不凭应用动作切目录。卡侧 CONFIG 不因应用而重发。
- 核对双卡慢尾、采集目录与每卡 A/B receipt，再核对双波长终图和 MP4。ring_input_edge、ring_fbp_progress、ring_first_render_ready 和 ring_video_* 分别定位输入、FBP、渲染与首写/cutoff；录像开始不取原始触发时间补帧。
- 软件测试入口包括 mainwindow_round_adopt_*、mainwindow_image_end_* 及 physical_round_normalizer_test。串行运行共享端口的用例。硬件同机测试与本地构建验证分别记录。

## 采集与成像独立操作

- 检查采集参数后直接开测，不需要先启用实时成像或确认旧／新预设。
- 采集中取消实时成像、应用新的成像参数、重新勾选。新成像配置从下一轮开始，不改变当前原始采集的分圈、保存或采集卡会话。
- 原始轮次仍由 Count／Timeout 源边界决定；成像所需 A-line 和通道由成像配置决定。请按实际硬件和扫描节拍填写参数。

> 2026-12-16（UTC+8）· 当前本地分支 `codex/raw-measurement-imaging-split-20261216`，从 `7f02b69` 分出。未推送、未改 `main`。请用配套主程序和 ImagingSvc，先核对原始 A/B 写回，再看成像和录像。

1. 若旧环形配置提示未确认，打开环形成像参数，核对总 A-line、有效通道数、控制触发与 Count/Timeout，选择“应用为下次采集预设”；普通“应用”只改成像。“设为默认”确认后仅写下次启动使用的预设。已有明确线性配置继续使用旧阈值；切换当前成像视图不改变采集预设或保存。开始测量不启动成像；成像订阅只使用上次应用的配置，在 FBP 就绪后等待真正下一轮起点。
2. 只换同数量的有效成像通道时，可撤勾、修改并应用、再勾选。若改总 A-line、通道数、控制前缀或分圈方式，先正常停测且核对写回，再重新开始测量。不要把图像末帧或按钮状态当作保存确认。
3. 回放时查 `measurement_started` 的预设、`raw_save_audit` 和 `save_request_settled`，另查 `imaging_revision_prepared`、`ring_fbp_progress` 与录像回执。STOP 部分发送失败时看 `measurement_stop_failed.localSends`；本机保留接收和写盘，不代表每张卡仍在运行。若需要关闭监听重新开始，先确认或复位所有卡；旧数据报没有设备会话号。实机和异机仍需单独验收，勿覆盖已可用版本或其配置。

### 上一候选接力

> 2026-12-16（UTC+8）· 本地回归修复 `codex/ring-preview-status-20261214-fix`：`b01e6e5` → `f6e7e15` → `7be62b6`（产品源码）→ `3473d12`（仅测试）。未推送，未改动 `main`。下一步是用配套主程序与 ImagingSvc 在原机核验旁路接纳；不能凭回环通过宣称现场问题消失。

1. **测量前**核对环形通道选择，点“应用”或“确定”；“设为默认”只写默认值。勾选实时成像锁编辑，撤勾即可编辑，停止收尾时的新配置不写入旧服务。若已开始原始测量，页面提示的是本次生效通道，修改的通道需下次测量才生效。要更正本次通道，先正常停测并确认，再应用配置、重新开测；不在物理轮中换通道。
2. 分开测试“先勾成像再开测”和“先开测再勾成像”，视频开、关都查一遍；等服务真正就绪后再触发，保持原总 A-line、块长、采样深度和轮次策略。核对弹窗和主面板的块数、完整性提示、原始 A/B 及两路录像回执。若首触发发生在就绪前，仍按既有规则等待下一物理轮。
3. 再遇等待：留存同一运行的 `imaging_assembler_initialized`、`imaging_queue_snapshot`、启动及物理轮事件，记录“本次测量配置”与待生效值。先查 `feedEnabled/feedReady/feedMask`、`channels` 和最近一次拒绝的来源会话/轮，再查组块与服务进度。计数口径、复跑入口、边界见 [PROJECT_STATUS.md](PROJECT_STATUS.md)。

### 上一轮交接

> 2026-12-16（UTC+8）· 实现分支 `codex/ring-preview-status-20261214`。本轮从 `be82b62` 线性推进；源码和测试 `b8f7ba2bb5171ae5df028121eaf3af2ec4a04d69`，`MC_410T_MultiCard` 子树 `7ecf4d902ebe0338895d0bd50af9454c48134af3`。未改 `main`、DAS 或物理相位判据，不用于正式采集。

1. 先读 [当前证据和复跑方法](PROJECT_STATUS.md)，主程序与 ImagingSvc 配套构建，不能混用旧服务；新 FBP 入口要求同实例的配置与 START 两次回执。
2. 先用回放逐轮核对 `raw_save_audit`、双轨录像回执、软件重建进度和末帧 PNG。界面预览合并不是重建丢块；录像正常不证明原始数据已对账，软件覆盖也不证明物理首触发。重建出错后手动重勾，实测下一物理轮恢复，不拿本轮剩余块判完整。
3. 后续设备验收需有独立触发头和激光相位记录；另测跨卡时序、慢盘压力、停测尾迹、异机部署和长时间运行。新包须按 [BUILD_STANDARD.md](BUILD_STANDARD.md) 在实际交付 SHA 重新配置和构建。

> 上一阶段接力（2026-12-14）：`codex/ring-preview-status-20261214` 最初从 `cb6af6a` 分出，沿实际重建进度 `7bcab71` 与文档 `e30583f` 线性推进；改进 FBP 逐流结算、触发顺序保护、标定与保存异常回执见 `130d711`，复核补正同卡控制序号锚及换轮/换向提示见 `bdebb04`，逐卡完整控制前缀核验见 `70693de`。DAS 暂缓，未作 Windows/CUDA 或硬件验收；接力步骤见 [PROJECT_STATUS.md](PROJECT_STATUS.md)。以下 canonical `main` 交付/验收仍保持原状。


> 更新时间：2026-12-03（UTC+8）。新开发基准仍为 latest `origin/main`。

用户于 2026-12-03 使用 `光声内窥实时成像系统-0889454`（`0889454eb306520508fb74147aa15af76da38426`）完成实机测试，
确认双波长实时成像窗口同步放大功能正常、主窗口名称已按版本正确更新，授权将实现分支
`codex/window-title-and-dual-sync-zoom-20261203` 普通快进接入远端 `main`；后续开发从最新 `origin/main` 开始。

当前 `main` 在 2026-11-07 环形实时成像基线与 2026-12-03 `c6f8bc1`（诊断存储配额/压缩导出、独立审核 R1–R8、
保存与环形成像对抗审查加固、日志分级与标定旁车默认暂停、前端零相位滤波边界修正与前段孤立坏点清理）之上，
进一步纳入了主窗口标题版本化（`光声内窥实时成像系统-<7位SHA>`）及 532nm/1064nm 双波长视图双向同步缩放。
实机确认限实际测试范围，八通道性能专项仍暂缓。
详见 [PROJECT_STATUS.md](PROJECT_STATUS.md)、[独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md) 及 [日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)。

## 接手要点

先读 [PROJECT_STATUS.md](PROJECT_STATUS.md)、[REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)
和 [BUILD_STANDARD.md](BUILD_STANDARD.md)，再读协作指南。实现分支保留为验收与接入追溯。

- **环形成像、双波长同步缩放与参数锁定**：同心圆折射精确核 FBP 默认优先 GPU 融合预处理并保留分段路径；DAS 与可选 STFT 保留，旧 FilteredDAS 及 `maskOutOfRange` 开关已退役。多卡按 RoundIdentity 和逻辑触发序号有界配对；顺逆均从九点钟起步，电机仅联动 `direction` 且纯换向按下一物理轮生效。实时成像开启时锁定成像参数；终帧配对 PNG 经独立控制线程异步交付并与预览隔离。双波长实时成像窗口默认开启 532nm/1064nm 双向同步缩放、平移、坐标轴范围编辑与还原视图（右键可切换），两波长色标范围及全视野 PNG 导出保持独立。
- **采集、直存与诊断治理**：直存队列、`raw`/save ownership 与成像/前端链严格分离；自动保存按完整测量身份轮转、支持双通道批次确认/回滚及故障尾帧排水；生产端默认暂停 `*.dat.jsonl` 标定旁车写入而不改变原始 A/B 文件轮次边界。主窗口标题由 `MainWindow::formatWindowTitle` 随 `PAIMAGE_GIT_SHA` 自动生成 `光声内窥实时成像系统-<7位SHA>`；主页面日志框仅显示操作结果与异常/未确认提示，高频明细下沉至有界磁盘配额的诊断记录，导出具备窗口隔离与完整性校验。
- **前端零相位滤波与坏点清理**：`FrontendFilter` 保持纯通用零相位滤波器并已修正边界外推；`FrontendPreprocessor` 仅在前端滤波启用时清理克隆副本前段短窗孤立坏点，滤波关闭时严格透传，不触碰 `raw` 或直存文件。
- **冻结语义与证据边界**：轮次、超时、保存顺序和诊断定义见 `PROJECT_STATUS.md` §4。旧 `MultiPortReceiver/PacketAssemblyBuffer` 不是生产入口。Layer 2b `T_arr`、额外 trigger 与前段解调坏点的底层硬件来源、发现早退 B 及全孔径八通道正式校准保持原验证边界。

## 已验收交付

当前已验收源码及 BuildIdentity：`0889454eb306520508fb74147aa15af76da38426`（`MC_410T_MultiCard` tree：`4e4aa586199b6775a7d31d9adc06c4e7195c4c76`）。
此前 2026-12-03 `c6f8bc1` 基线、2026-11-07 本地交付包（`4c83ecf7b0dc0e0be8ca901ca952b7521f79393a`）及 2026-11-04 验收包（`1fb9478`）继续作为历史追溯。
本次文档收尾不会生成新二进制，也不重标旧包；后续正式交付须针对目标 exact SHA、tracked-clean 状态重新 configure/build。

## 本地工作区

本地旧 main d3054d5 含一份独有文档/开发配置提交，与已验收链分叉，保留不改；
不要 reset/rebase 或隐式接入旧 main 内容。
未跟踪文件、frozen _migration_pack 和旧 _pending_delete 保持原样，最终删除仅由用户执行。
