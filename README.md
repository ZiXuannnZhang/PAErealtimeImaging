# PAERealtimeImaging

## 多卡同步准入加固、40 Hz 突发恢复与退出死锁修复（V4.1–V4.3.1，2026-12-28）

开发分支 `codex/fpga-ui-layout-polish-20261221-212645` 已在 `a6ea5df` 之上提交并快进推送 `6793171`（`origin/codex/fpga-ui-layout-polish-20261221-212645`，版本保持 v1.1.0）。本轮闭环实机中途停止触发的跨卡序号偏置、40 Hz 实时成像突发微抖动缺块以及异常/超时退出死锁三类问题：

- **跨卡序号失步拦截与有界同步准入（V4.1–V4.2）**：新增 `CardSequenceSkew` 与 `SyncAdmission`，在采集源侧实时判定多卡 `triggerSeq` 偏置并单向锁定（`state=3` 拦截错位合流并提示复位采集卡），配合 4.5 ms 边界保护与稳态重频跟踪保证 ≤ 40 Hz 稳态零误杀；`PAEIICM` 同步补齐 DAQ 通道停机脉冲补完 RTL（`FINISH_PULSE_ON_STOP`）与上位机 `STOP` 排空超时等待。
- **40 Hz 突发微抖动缺块修复（V4.3）**：引入频率自适应准入预算 `admissionBudgetNs(t)`（40 Hz 下 200 ms）与同轮 `Proof` 位置链桥接，消除宿主机短时抖动引发的 199/200 缺块及终帧 PNG 无法落盘，同时保持失步样本零误放行。
- **生产异常退出死锁修复（V4.3.1）**：`ScanReport` 改为进程生命周期单例并接入 `qAddPostRoutine` 自动停机，新增幂等有限等待 `requestShutdownReports()` / `shutdownReports()`；`MainWindow::finishWindowClose()` 5 秒超时后立即非阻塞通知停机，`main.cpp` 在销毁 `DiagnosticRecorder` 前显式 `shutdownReports(3000)` 并卸载 Windows Qt 消息处理器，消除 CRT `atexit` `thread.join()` 与 Qt6Core 日志锁互锁。

全量串行离线回归通过（`build/v4_3_1-tests` 104/104、`build/v4_3_1-app` 61/61），异机绿色包 `PAE_V4.3.1_Win64_1838c1c7.zip` 已由用户完成联合采集卡与示波器实机测试且未发现阻塞点。详见 [PROJECT_STATUS.md](PROJECT_STATUS.md) 与 [交接记录](HANDOFF.md)。

## 自动复位与仅 CLK 预热（2026-12-26）

本地分支 `codex/fpga-ui-layout-polish-20261221-212645` 在 `70ef1ac` 上完成源码与测试提交 `964eb6e` 及收口修复 `1ace08c`（`Uncertain` 单击恢复 `STOP`、`QPointer` 来源校验、`paimage_start_overflow` 测试竞态修复），版本保持 v1.1.0。集成端在方向滑块下方提供默认关闭的「自动复位」。本机电机和 DAQ 同时运行时可随时切换。纯电机请用「复位本轮」。中途停止反向后可关闭自动开关，手动退完可信余额。

双端预热只接受 1–85 整数秒。启用预热并等待激光时，只有 CLK 持续输出，正式窗口才输出 Q、电机和 DAQ。双激光从 1 开始交替。旧配置报错时保留原值，修正后点击「离线检查」保存。隔离构建位于 `MC_410T_MultiCard/delivery/build/auto-return-warmup-mingw_debug/bin`（串行回归 `build/tests` 74/74、`auto-return-warmup-mingw_debug` 59/59 全部通过）。离线验收及待实机项见 [交接记录](HANDOFF.md)。

## 本地开发进展：前端精修 R2（2026-12-26，UTC+8）

当前工作分支 `codex/fpga-ui-layout-polish-20261221-212645` 在 `v1.1.0`（`135c2f4`）之上本地提交了前端精修 R2（源码与测试提交 `37288c5`，未推送、暂未更新正式构建目录 `build/mingw_debug/bin`，版本号保持 `v1.1.0`，`release/v1.1.0` 与 `origin/main` 均未推进）：

- **五项前端精修**：
  1. `06-disabled` 预热行四阶态区分（`level="3"` 无目标禁用态 `#5B6866` 底色、滑轨局部 `0.55` 透明度、标题满不透明 `#D5DEDC`、运行锁定保留 `level="2"` 且蜂鸣器独立可用）；
  2. 「时序预览」集成态左侧通道栏三行居中紧凑排布（仅 `Mode::Integrated` 收窄至 `98px`，绘图区增宽 `51px`，通道名统一柔和蓝 `#6CAEFF`，横轴刻度防左侵 `"时间 μs"`，`Mode::Standalone` 零回归）；
  3. 「单电机」顺/逆时针滑块改为低饱和反色银灰（`#BDC6D4` / `#151921`，禁用 `0.48` 透明度）；
  4. 「开始监听」常态按钮由绿改为主动作蓝（停止中保持珊瑚红、禁用态 `#22262F`、「已连接」保持绿色）；
  5. 左右控制与采集交互区跨高度响应式布局重构（左栏顶部固定「连接」+「运行」含急停，`控制日志` 移入 `paramScroll` 底部并设 `stretch(1)`，两张日志卡垂直固定尺寸绝不压缩，两栏各自按内容独立溢出并在大/中屏底对齐）。
- **验证与状态**：独立构建目录 `build/r2-mingw_debug` 已完成全套离线回归（`build/tests` 74/74、`r2-mingw_debug` 100% 57/57、125% `V1–V12`、`PAEIICM` 独立端核心及浅色 `--test-ui` 全通过）与本机运行目视检查（通过）。详见 [PROJECT_STATUS.md](PROJECT_STATUS.md) 与 [HANDOFF.md](HANDOFF.md)。

## 发布分支：release/v1.1.0（2026-12-26，UTC+8）

分支：`release/v1.1.0`（同步推进开发分支 `codex/fpga-ui-layout-polish-20261221-212645`，打标签 `v1.1.0`，暂不推进 `origin/main`）。单源版本号升级至 **`v1.1.0`**（主程序 `PAimageReceiverDiagnostics_v_1_1_0.exe`、标题栏 `光声内窥实时成像系统 v1.1.0-<7位SHA>`，配置文件 `PAimageReceiverDiagnostics.ini` 与 `%LOCALAPPDATA%\PAEIICM\config.json` 保持无版本号继承）。

本版本主要变更：
- **前端视觉优化（风格 1 静谧暗灰 + 方案 α）**：重构集成控制与采集卡片配色、6 处纯 `QPainter` 胶囊开关（零 SVG 插件依赖）、输出开关与预热三阶低饱和反色大底板、「连接」卡片横向并排并与「网络控制」等宽等高、停止运行按钮按运行态动态变色、顶部圆角统一蓝色标签页、侧栏三页柔和暗色主题与底栏卡状态「丢失:」文案；隐藏「刷新间隔」与「文件后缀」至 EXE 同目录 `PAimageReceiverDiagnostics.ini`（缺键默认 `RefreshRate=1`、`FileSuffix=""`），并将实机验证参数内置为 `resources/default_settings.ini` 首次启动出厂默认模板。
- **仓库结构精简**：自本分支起永久移除 `PALiveImagingSimSender/` 与 `RadiusCalibration/` 两个目录，后续不再纳入本项目；留存 `docs/scan-control-v3/` 最终扫描记录与复位本轮设计规范以备查。
- **验收边界与下一轮待办**：已完成本机目视与联合采集卡实机测试（未发现与预期不符）；物理电机与激光器带载测试待后续实机执行；`06-disabled` 场景下预热行禁用态背景亮度微调归入下一轮改进。详见 [PROJECT_STATUS.md](PROJECT_STATUS.md) 与 [HANDOFF.md](HANDOFF.md)。

## 当前实机候选：按测量状态开放操作（2026-12-23）

先启动监听，再开始测量。确认测量已启动后，实时成像、自动保存和手动保存才可操作，默认都未开启。测量中成像与保存相互独立；手动和自动保存互斥。成功停止测量会清除本次选择，并按原有顺序结算保存。再次测量或重新监听时不会自动恢复上一轮的选择。[复测步骤与运行入口](HANDOFF.md) · [离线验证证据](PROJECT_STATUS.md)。

以下为先前候选的历史记录；开关现行条件以上述说明为准。

## 本地实机候选：FPGA 方向、成像开关和逐卡计数（2026-12-23）

当前工作分支 `codex/fpga-ui-layout-polish-20261221-212645`，从已做现场测试的 `f1e7fd01` 继续。电机 1 的首段方向改为**顺时针低、逆时针高**；原先保存的中文方向不变，发出的 DIR 电平会改变。参数窗关闭后，成像开关按当时服务状态恢复；采集卡状态栏显示**该卡本轮完整帧**，不再把全卡可见触发数当成本卡已采集数。软件回归、包身份和实机复测要点见 [PROJECT_STATUS](PROJECT_STATUS.md) 与 [HANDOFF](HANDOFF.md)。

## 整合发布分支：release/fpga-integration-v1.0.0（2026-12-21，UTC+8）

分支：`release/fpga-integration-v1.0.0`（从采集基线 `fa16bc8` 分出并合入 `PAEIICM v1.1.0` `ada3c53`，未接入 `origin/main`）。在采集主程序 `MC_410T_MultiCard/delivery` 中通过单源纯 C++17 库 `PAEIICM/core`（`paf8_core`，零 Qt 依赖）集成独立四区 FPGA 控制面板、`PAF8 v6.8` 串口控制、首触发同步方向绑定与会话级触发计数观察，并自本分支起引入单源版本号管理（`v1.0.0` → 主程序 `PAimageReceiverDiagnostics_v_1_0_0.exe`、标题栏 `光声内窥实时成像系统 v1.0.0-<7位SHA>`，配置文件保持无版本号继承）。已验证源码 / BuildIdentity 为 `b75cd204c27450753dbbdf797b9f77bc51e72714`；完整验证结果与实机边界见 [PROJECT_STATUS.md](PROJECT_STATUS.md) 与 [HANDOFF.md](HANDOFF.md)。

## 持续测量时应用分轮与成像设置（本地候选）

不需要停止再开始。未收到新轮首个不同的物理触发时，应用立即给该轮生效；已进入本轮后，当前轮仍用原来的触发数、起始控制过滤及 Count／Timeout，应用值从下一真实轮开始生效。第一枚起始控制触发也算已入轮。若当前同时禁用 Count 且超时为 0，应用不会替当前轮制造边界。

成像仍通过成像勾选框和成像参数管理；开始／停止测量只控制采集。原始数据目录只在真实分轮时变化。已经获得足额重建的双路终图可以先于物理轮结束落盘；录像以最早真实输入截止为准，不固定补头或延长时长。

## 本地候选：原始测量与实时成像解耦（2026-12-16，UTC+8）

分支：`codex/raw-measurement-imaging-split-20261216`，基线 `7f02b69`。开始/停止测量只控制原始采集；成像勾选框单独控制环形重建。采集会话冻结分圈和采样设置，兼容的同数量通道换选在下一轮扫描启用。旧环形配置若无法确认采集预设，先显式确认再开始；切换成像视图不能解除限制或关闭原始保存。没有实机验收，未推送或接入 `main`。见 [状态及验证](PROJECT_STATUS.md) 和 [操作交接](HANDOFF.md)。

## 上一候选：实时成像回归排查（2026-12-16，UTC+8）

本地修复分支 `codex/ring-preview-status-20261214-fix` 从 `b01e6e5` 延伸，产品源码见 `7be62b6`，测试补正见 `3473d12`。环形弹窗和主面板共用服务确认的重建块数；只要未勾选“实时成像”，即可编辑成像参数。采集中的通道更改留待下次测量，当前通道和不能接收的情况有明确提示。

**现场故障定位在成像旁路拒收，旧日志不足以确定拒收子因。** 本分支补正通道状态一致性并增加决策证据，未完成实机复测，未并入 `main`。详见 [当前证据](PROJECT_STATUS.md) 与 [复测步骤](HANDOFF.md)。

## 上一轮实现分支进展（2026-12-16，UTC+8）

本分支 `codex/ring-preview-status-20261214` 在 `be82b62` 之后增加逐卡原始保存对账、有界双轨录像收尾及改进 FBP 的启动确认和故障恢复，源码和测试见 `b8f7ba2`。主程序和 ImagingSvc 必须配套。**软件测试候选，不代表实机验收或接入 main。** 证据及待测项见 [PROJECT_STATUS.md](PROJECT_STATUS.md)，接手步骤见 [HANDOFF.md](HANDOFF.md)。

## Current status (canonical main)

用户于 2026-12-03 使用 `光声内窥实时成像系统-0889454`（`0889454eb306520508fb74147aa15af76da38426`）完成实机测试，
确认双波长实时成像窗口同步放大功能正常、主窗口名称已按版本正确更新，授权将实现分支
`codex/window-title-and-dual-sync-zoom-20261203` 普通快进接入远端 `main`；后续开发从最新 `origin/main` 开始。

当前 `main` 在 2026-11-07 环形实时成像基线与 2026-12-03 `c6f8bc1`（诊断存储配额与压缩导出、独立审核 R1–R8 修复、
保存与环形成像对抗审查加固、主页面日志分级与生产端标定旁车默认暂停、前端零相位带通滤波边界修正与前段孤立坏点清理）之上，
新增主窗口标题版本化（`光声内窥实时成像系统-<7位SHA>`）及 532nm / 1064nm 双波长视图双向同步缩放与平移联动（默认开启，右键可切换，色标与全视野 PNG 导出保持独立）。
实机确认限用户测试范围，八通道性能专项仍暂缓。
详见 [PROJECT_STATUS.md](PROJECT_STATUS.md)、[独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md) 及 [2026-11-07 历史验收记录](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md)。

## Canonical documentation

按以下顺序读取（**权威顺序**以 `Codex-GitHub双端联动快速上手.md` §1 为准，两处清单同一套治理文档）：

1. `PROJECT_STATUS.md` — 当前项目与验证状态；
2. `REPOSITORY_BASELINE.md` — branch / history / merge governance；
3. `BUILD_STANDARD.md` — Windows build、runtime provenance、delivery；
4. `HANDOFF.md` — 简洁的当前接力入口，不替代上述三份治理文档；
5. `Codex-GitHub双端联动快速上手.md` — ChatGPT / Codex 协作方式；
6. `MC_410T_MultiCard/delivery/README.md` — 当前生产采集/实时成像架构；
7. `CODEX_REPORTS/README.md` — 历史执行、验证与诊断档案说明。

任务特殊要求以 `codex/task-docs:TASKS/<task>.md` 为准，可覆盖上述治理文档中与之冲突的条款。

## Production data path

```text
FPGA cards
 -> PaimageAcquisition::SocketReceiver
 -> SourceCore
 -> HostOutput
      -> CardFrame -> FileSaver
      -> SyncFrame -> DataProcessor::deliverAssembled
           -> FramePublisher (raw group, optional)
           -> FrontendPreprocessor (async clone / head-spike sanitize when filtering / zero-phase filter / display preparation)
                -> DisplayBuffer
                -> Ring feed -> RingBlockAssembler
                     -> ImagingController -> ImagingSvc -> ring_recon_cuda
```

旧 `MultiPortReceiver / PacketAssemblyBuffer` 代码仍可用于兼容、工具或测试，但不是 current
production UDP ingress owner。

## Round model

```text
RoundIdentity = (measurementSession, roundGeneration)
```

核心行为：

- 每轮前 `startupFilterTriggerCount` 个 new distinct physical identities 可被过滤；
- 多卡同一 physical trigger 共享分类；
- `disableCountBoundary=false`：configured logical count 是 CountBoundary；
- `disableCountBoundary=true`：configured count 只是 realtime imaging cap，raw/save 继续到 timeout；
- physical idle timeout 由 PAimage poll chain 单一拥有；
- timeout closure 保证 save binding、old presentation capture、Ring/CUDA reset 与 stale rejection；
- variable/early round 不伪造 reconstruction completion。

## Build

正式 Windows 构建：

```powershell
Set-Location <repo>\MC_410T_MultiCard\delivery
cmd /c build_ring_fbp_cuda.cmd
cmd /c build_mingw_debug.cmd
```

主要产物：

```text
PAimageReceiverDiagnostics_v_1_1_0.exe  # release/v1.1.0 版本化主程序（由 CMakeLists.txt 单源派生）
ImagingSvc.exe
ring_svc_selftest.exe
ring_udp_replay.exe
```

依赖来源、SHA256、delivery staging 和 BuildIdentity 规则只以 `BUILD_STANDARD.md` 为准。

## Repository layout

- `MC_410T_MultiCard/delivery/` — production application / ImagingSvc / Ring reconstruction；
- `PAEIICM/` — 独立 FPGA 控制模块（`core/` 纯 C++17 控制库 `paf8_core`、`ui/` Qt 6 独立程序与复用控件、`firmware_v6_8/` Zynq-7010 PAF8 v6.8 固件源码）；
- `实时重建脚本/` — historical MATLAB algorithm reference；
- `CODEX_REPORTS/` — engineering history/evidence archive；
- `docs/history/` — repository migration history；
- `docs/scan-control-v3/` — 扫描记录与「复位本轮」最终设计规范；
- `_migration_pack/` — frozen migration/provenance package。

## New development

新任务默认从 latest `origin/main` 开始：

```powershell
git fetch --prune origin
git switch main
git merge --ff-only origin/main
git switch -c codex/<task-name>-<timestamp>
```

除非 task document 明确指定 reviewed baseline，否则不要从 Session A/B/C/D、START、
physical-round 或 integration historical branches 开始新开发。
