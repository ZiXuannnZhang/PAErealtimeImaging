# PAERealtimeImaging 当前项目状态

> 更新时间：2026-12-03（UTC+8）。分支治理见 [REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)，构建交付见 [BUILD_STANDARD.md](BUILD_STANDARD.md)。

## 1. 当前结论

用户于 2026-12-03 确认基于 `c6f8bc1d7396be0dc5ab9d0f8b92cda9060b7926` 的实机测试中，前端零相位滤波引起的头部波形失真问题已解决，且实现分支 `codex/operator-log-raw-sidecar-20261119` 上自 2026-11-07 以来累积的未验收功能在本轮实机测试中均暂未发现问题。用户授权将 `c6f8bc1` 普通快进接入远端 `main`；后续开发从最新 `origin/main` 开始。

本轮快进共纳入 72 个线性提交（`106fa5d..c6f8bc1`），在 2026-11-07 环形实时成像基线之上新增并稳定了：诊断存储配额/压缩导出与界面精简、独立审核 R1–R8 可靠性及导出隔离修复、保存与环形成像对抗审查修复（独立线程 PNG 交付、参数锁定、多卡尾帧排水）、主页面运行日志分级与生产端标定旁车默认暂停、以及前端零相位带通滤波边界修正与滤波前前段孤立坏点清理。实机确认限本轮用户实际测试范围，八通道性能专项仍暂缓。

- 本轮以普通快进将实现分支接入 canonical `main`；接入前的远端 `main` 是 `106fa5dfaa90b199a0f66d50aca3243fd36fe3fc`，为 `c6f8bc1` 的直接祖先。此前 2026-11-07 已验收源码 `4c83ecf`（[验收记录](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md)）及 2026-11-04 已验收包 `1fb9478`（[验收记录](CODEX_REPORTS/main-acceptance-20261104/README.md)）保留历史追溯。
- 本轮验收发布分支：`codex/operator-log-raw-sidecar-20261119`。验收子树 `MC_410T_MultiCard` 为 `d76cbcb42a2ff8e66f4a58a97336f132d273df28`；文档收尾仅更新项目一级目录文档，严格保持该生产/测试子树不变。
- A/B/C/D、发现早退 A / count-boundary、2026-11-04 及 2026-11-07 环形成像实机结论沿用各自已测范围。Layer 2b `T_arr` 未独立测量，发现早退 B 待决定，额外 trigger 的 FPGA/LabVIEW 精确来源与前段解调坏点（`idx=1`）的硬件/解调源头均未证明。

## 2. 当前 main 的核心生产实现

- **环形成像与多卡配对**：保留 START-admission、`PhysicalRoundNormalizer`、`RoundIdentity`、超时/保存隔离及前端链；提供同心圆折射精确核 FBP（融合/分段 GPU 预处理双路径、批量 GPU cuFFT STFT）与 DAS（可选 STFT），已移除可配置采样边界开关（`maskOutOfRange`）；多物理卡按物理轮次与逻辑触发序号有界配对并按物理通道升序组块；顺逆九点钟起步，电机仅联动 `direction` 且纯换向按下一物理轮生效、不重启成像服务；开启实时成像时锁定成像参数。
- **采集、保存与独立审核修复（R1–R8 及对抗审查）**：按采集卡隔离尾帧与 `_late` 封尾，同帧转换冻结元数据，Ring 输入所有权与共享内存映射生命期绑定，仅对有效采样载荷确认收齐，停写与前端线程回收有界；双通道原始保存按完整测量身份轮转、支持批次确认与部分建文件回滚、自动保存目录故障后对在途多卡尾帧完成排水与回执结算；终帧配对 PNG 经独立控制线程异步交付并与预览锁定隔离；原始采集启动不阻塞于 Ring 就绪。详见 [独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md)。
- **诊断存储、日志分级与标定旁车**：退役手动实验标记与集成系统抓包脚本；诊断目录支持磁盘字节配额、保留期清理与 MinGW `libz` 压缩导出，三类 trace / LoopLog 滚动窗口具备导出隔离与完整性判定。主页面日志框仅呈现操作结果及需要关注的异常/未确认事件，日常采集/成像/保存明细下沉至诊断记录；生产端默认暂停 `*.dat.jsonl` 标定旁车写入，同时保持原始 A/B 文件轮次边界与序号避让独立不变。详见 [日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)。
- **前端零相位滤波与前段坏点清理**：`FrontendFilter` 完成全窗零相位带通滤波及端点外推边界修正（`fc210b7`）；`FrontendPreprocessor` 在任一前端滤波路径启用时，对前端克隆副本头部短窗内的孤立解调坏点执行稳健检测与线性插值清理（`c6f8bc1`），滤波全部关闭时严格透传原始波形，`raw`/直存链路完全不受影响。

## 3. 验收、构建身份与追溯

| 对象 | 身份 / 状态 |
| --- | --- |
| 已验收源码 / BuildIdentity | `c6f8bc1d7396be0dc5ab9d0f8b92cda9060b7926` |
| 已验收 `MC_410T_MultiCard` 子树 | `d76cbcb42a2ff8e66f4a58a97336f132d273df28` |
| 软件验证与独立复核 | 各阶段定向回归、独立审核 R1–R8 组合验证及 `c6f8bc1` 前端滤波/坏点清理白盒与实机离线数据复核通过 |
| 实机结论 | 用户确认基于 `c6f8bc1` 的实机测试中滤波失真问题已解决，且自 `106fa5d` 以来的未验收功能暂未发现问题；限实际测试范围 |
| 追溯 | [独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md)、[日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)、[2026-11-07 历史验收记录](CODEX_REPORTS/ring-realtime-acceptance-20261107/README.md) |

本次文档收尾不重标旧包，不重建二进制，也不归档新的本地交付 ZIP。历史 2026-11-07 验收包（`4c83ecf`）及 2026-11-04 验收包（`1fb9478`）继续保留原 BuildIdentity 追溯。八通道性能专项仍暂缓；既有 7 / 4007 继续作为现场观察而非协议常量。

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
- 7 / 4007 仍为现场观察与配置，不是协议常量；额外 trigger 与前段解调坏点的底层硬件来源均未证明。

## 5. 分支角色与下一步

新任务默认从 latest `origin/main` 新建任务分支。本轮实现发布分支为 `codex/operator-log-raw-sidecar-20261119`；
已线性包含 `codex/diagnostic-storage-cleanup-20261108`（`52bfb2a`）、`codex/independent-audit-repair-20261111`（`3a2bb1a`）、`codex/audit-risk-fixes-20261118`（`00daa35`）、`codex/r8-export-retention-20261118`（`33cebc2`）、`codex/save-ring-review-followup-20261119`（`068e424`）及 `codex/save-ring-review-068e424-20261119`（`44cc5e6`），所有远端历史 refs 保留。
分叉评审分支 `codex/save-ring-review-20261119`（`ac33de0`）已被后续修订线替代，仅保留追溯不隐式合入。
发现早退 B（本地绑定默认值和 tooltip）仍待决定；`codex/task-docs` 不是生产实现。
ring-zero-phase 仅作数值参考，DAS B-tier 继续停维护。Layer 2b `T_arr`、额外 trigger / 前段坏点硬件根因及全孔径八通道正式校准保留原验证边界。

## 6. 本地工作区与保留

本地旧 `main`（`d3054d51e19570a6ef38774b8a82326738dce53b`）有独有文档/开发配置提交，
与 canonical 链分叉，原样保留，不 reset/rebase、不隐式接入。
未跟踪文件和 frozen handoff 保持原样；原始数据、校准和硬件证据不随本轮源码推送。
旧 `_pending_delete` 的最终删除仅由用户执行。
