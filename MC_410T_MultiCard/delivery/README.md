# PAimageReceiverDiagnostics — 当前生产采集与实时成像说明

> 2026-10-19 联合候选：本实现分支 `codex/ring-timevar-lowpass-20261016` 在已审核
> `eed98f0` 上新增 FilteredDAS，保留时变低通及启动拒绝修复，旧双极/低频补偿已移除。
> 未合并 main；两增强的实机视觉、真实采集与 T_arr 待用户联合验收。
> 任务、测试、性能和 exact-SHA 联合包入口见 `CODEX_REPORTS/ring-filtered-das-20261019/README.md`。


> 当前项目状态以仓库根目录 `PROJECT_STATUS.md` 为准；构建/交付以 `BUILD_STANDARD.md` 为准。
> 本 README 只描述 `MC_410T_MultiCard/delivery` 在 canonical `main` 中的当前生产架构。

## 1. 当前状态

截至 2026-09-18：

- canonical source baseline = latest `main`；
- START-admission 软件修复已包含在 canonical ancestry；
- Session A/B/C/D 的 PhysicalRound / RoundIdentity / timeout / realtime-cap 工作已集成；
- 用户实机验证当前范围内未发现与预期不一致，正式状态为
  `PASS_FOR_CURRENT_SCOPE`；
- 底层额外 startup trigger 的精确 FPGA/LabVIEW 来源仍未证明；
- “7 / 4007”是当前现场观察与操作配置，不是协议常量。

## 2. 当前生产采集链

```text
FPGA cards
  -> Windows UDP sockets
  -> PaimageAcquisition::SocketReceiver
  -> PaimageAcquisition::SourceCore
       measurement/session admission
       per-card trigger assembly
       TriggerGap / partial diagnostics
  -> PaimageAcquisition::HostOutput
       -> CardFrame -> save queue -> FileSaver
       -> SyncFrame -> DataProcessor::deliverAssembled
            -> DisplayBuffer
            -> ImagingBypass -> RingBlockAssembler -> ImagingController/ImagingSvc
            -> FramePublisher (optional)
```

历史 `MultiPortReceiver -> DataProcessor -> PacketAssemblyBuffer` 仍保留在源码/测试中，
但不是当前生产 UDP ingress owner。

控制链：

```text
MainWindow
  -> NetworkController
  -> PaimageAcquisition::Backend
  -> ControlState / ControlSocket
  -> CONFIG / START / STOP
```

CONFIG 成功要求当前事务收到全部目标卡 60 字节 CONFIG ACK；18 字节 ready packet
只表示设备就绪，不替代配置确认。

## 3. START admission

当前 canonical source 已包含按卡 START admission fence/hold-release/fail-closed 逻辑。
它解决的是软件 admission race，不应被扩大解释为：

- 已证明历史现场 startup-loss 的唯一根因；
- 已排除 NIC/driver/socket/FPGA 的独立丢包来源；
- 已证明额外 startup trigger 的底层产生机制。

现场因果分析仍应使用 stage-1/stage-2/control trace 与必要的系统抓取。

## 4. Physical round / RoundIdentity

生产 round policy 由 shared `PhysicalRoundNormalizer` 负责。

```text
RoundIdentity = (measurementSession, roundGeneration)
```

主要规则：

- `startupFilterTriggerCount=X`：过滤每轮前 X 个 **new distinct physical trigger identities**；
- 多卡同一 physical trigger 共享一个分类结果，不按 packet/card 重复消费 slot；
- `disableCountBoundary=false`：configured logical count 保持 CountBoundary/final 语义；
- `disableCountBoundary=true`：configured count 只限制 realtime imaging；
  raw/save 在同一 physical round 中继续，直到 timeout；
- active physical-idle timeout 由 PAimage 20 ms poll chain 单一负责；
- timeout 可关闭 partial-startup round；
- timeout 后 AutoSave binding、old presentation capture、Ring residual discard/reset、
  stale cutoff 按冻结顺序执行；
- early/variable round 不生成 synthetic completion 或 synthetic partial Ring block。

详细历史证据：
`CODEX_REPORTS/session-abcd-closeout-20260918/`。

## 5. 保存与成像隔离

保存与实时成像是独立执行边界：

- CardFrame 进入有界 save queue / FileSaver；
- realtime Ring feed 经 `ImagingBypass` 独立有界队列；
- 成像服务未就绪、队列满、stale session 等不会被当作 UDP ingress loss；
- 成像旁路丢弃不应改变已接受 raw/save 对象的 round ownership；
- timeout 后旧 identity 的 sync/presentation fail closed，不重新进入新 round。

原始保存文件以 `measurementSession + roundGeneration` 为封存单位。计数边界等各卡末帧
进入保存队列，最多等待一个 100 ms 组包窗口；空闲超时直接在保存队列插入旧轮封存命令。
封存命令只处理对应旧轮，不会关闭随后打开的新轮。封存后的旧帧按原轮次保存到
`_late/session-<会话>-round-<轮次>/`，不在正式目录补开同轮文件。
自动保存的快速停止／重启测量目录分配规则仍沿用原实现。

每组 A/B `.dat` 仍为无头 float16；同序号的 `CardN_ChA_*.meta.jsonl` 给出 A/B 文件名、
采样深度、轮次和保存代，以及每条记录的触发号、行号、接收时间和载荷完整性。
`complete=false` 说明记录存在但采集载荷不完整；`.invalid` 标记说明 A/B/索引
不能保证回退到同一个记录边界，该组文件不可用于分析。`_late` 中的记录须核对触发归属后再使用。

停止保存后不再接收新帧，但会写完已经入队的帧并关闭文件；界面会报告队列处理完成。
保存队列满或单卡写盘失败会停止接收新的保存数据并告警，其他卡已入队的记录继续处理。
导出日志中用 `save_drained`、`save_fault` 和 `save_late_frame_quarantined` 核对结果。

历史隔离实现与测试材料已归档到
`CODEX_REPORTS/acquisition-startup-history-20260907-13/imaging-isolation-20260911/`。

## 6. Trigger-gap / UI diagnostics

当前 production full-trigger gap owner：

```text
SourceCore per-card progression
 -> Decision::TriggerGap
 -> NetworkControllerPaimage observation sink
 -> CardStats
```

UI 语义：

```text
缺失   = triggersPartial
跳号数 = missingTriggerCount
丢包   = packetsDropped
已采集 = Normalizer physical distinct count
已过滤 = Normalizer startup-filtered count
```

same-session trigger sequence reset recovery 的 back-jump threshold 为 256；
small backstep 不计 gap、不 re-anchor。

## 7. Ring / CUDA production boundary

环形成像生产链使用：

```text
ImagingBypass
 -> RingBlockAssembler
 -> ImagingController
 -> ImagingSvc
 -> ring_recon_cuda
```

RoundIdentity 是 Ring / UI / service 边界的 ownership key。旧的按固定块数推断 round、
独立 UI timeout owner、synthetic completion 等方案均不是当前行为。

CUDA rebuild / dependency / delivery 规则不要在本 README 维护第二套版本；
统一遵循根目录 `BUILD_STANDARD.md`。

## 8. 电机扫描参数联动（LabVIEW → 本程序）

本程序每 `PollMs`（默认 500 ms）读取 LabVIEW 桥接写入的
`motor_scan_params.json`（`formatVersion` 1）。只有 `direction` 参与成像联动；
`xStepsNum`、`xStepsPerPeriod` 等字段可以保留，程序忽略它们。
每圈总 A-line 数继续由环形成像参数设定。

```text
motor_scan_params.json -> MotorScanLinkageMonitor
  -> 轮次开始时锁定 direction
  -> RingBlockAssembler（A-line 角度）/ ImagingSvc（重建方向和扇区）
```

联动时顺、逆均从九点钟开始，物理通道按序号升序沿旋转方向分配扇区。
顺时针对应 `sectorCcw=1`，逆时针对应 `sectorCcw=0`。
纯换向在下一物理轮生效，复用当前成像进程和重建资源。首次从手动起点切到
九点钟且起点确有变化时，仍需重新配置服务。

触发闩锁默认开启：收到本轮首个物理触发（`RoundStarted`）后冻结方向应用，
源空闲超时（`TimeoutBoundary`）或计数边界（`CountBoundary`）后恢复。
冻结期间继续读文件；已进入重建的数据始终使用所属物理轮绑定的方向。

INI 组 `[MotorScanLinkage]`：`Enabled`、`ParamsFile`（默认 `<exe目录>` 下）、
`DirectionInverted`、`PollMs`、`TriggerLatch` 均有默认值。旧配置中的
`TotalAlinesRule` 不再生效。

## 9. Build

正式 Windows 默认入口：

```powershell
Set-Location <repo>\MC_410T_MultiCard\delivery
cmd /c build_mingw_debug.cmd
```

正式构建必须：

- 在待交付 exact commit 上重新 configure；
- tracked tree clean；
- 使用 BUILD_STANDARD 规定的 Qt/MinGW/CMake/Ninja 与 runtime provenance；
- 记录 BuildIdentity 和关键 DLL SHA256。

主要产物：

```text
PAimageReceiverDiagnostics.exe
ImagingSvc.exe
ring_svc_selftest.exe
ring_udp_replay.exe
```

## 10. 当前文档入口

- `docs/README.md` — 当前模块文档索引；
- `docs/诊断日志导出.md` — 诊断 ZIP 的使用与判读；
- `docs/ZeroMQ依赖说明.md` — 当前 ZeroMQ runtime/import-library 约束；
- `docs/环形重建增强.md` — 未验收的环形 H(f)/双极补偿实现边界与验证要求；
- `tools/paimage-trace-schema.md` — PAimage trace schema；
- `tools/startup-looplog-schema.md` — startup loop log schema；
- `src/RingRecon/README.md` — CPU reference/verify 工具；
- `src/RingReconCuda/README.md` — CUDA source/rebuild/selftest 说明。

M2/M3、旧 UDP 模拟接入、旧 SHM/round 方案和阶段测试报告均已归档到
`CODEX_REPORTS/`，不再作为当前产品说明。
