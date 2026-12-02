# HANDOFF — PAERealtimeImaging 当前接力入口

> 更新时间：2026-12-03（UTC+8）。新开发基准仍为 latest `origin/main`。

用户于 2026-12-03 确认基于 `c6f8bc1d7396be0dc5ab9d0f8b92cda9060b7926` 的实机测试中，前端滤波失真问题已解决，
且实现分支 `codex/operator-log-raw-sidecar-20261119` 上自 2026-11-07（`106fa5d`）以来累积的未验收功能在本轮实机测试中均暂未发现问题。
用户授权将 `c6f8bc1` 普通快进接入远端 `main`；后续开发从最新 `origin/main` 开始。

本轮在 2026-11-07 环形实时成像基线之上纳入 72 个线性提交，涵盖诊断存储配额与压缩导出、独立审核 R1–R8 修复、
保存与环形成像对抗审查加固（独立线程 PNG 交付、实时成像参数锁定、多卡尾帧排水）、主页面运行日志分级与生产端标定旁车默认暂停、
以及前端零相位带通滤波边界修正与滤波前前段孤立坏点清理。实机确认限实际测试范围，八通道性能专项仍暂缓。
详见 [PROJECT_STATUS.md](PROJECT_STATUS.md)、[独立审核索引](CODEX_REPORTS/independent-audit-20261111/README.md) 及 [日志与旁车方案](CODEX_REPORTS/save-ring-adversarial-review-20261119/OPERATOR_LOG_AND_RAW_SIDECAR_PLAN_44CC5E6.md)。

## 接手要点

先读 [PROJECT_STATUS.md](PROJECT_STATUS.md)、[REPOSITORY_BASELINE.md](REPOSITORY_BASELINE.md)
和 [BUILD_STANDARD.md](BUILD_STANDARD.md)，再读协作指南。实现分支保留为验收与接入追溯。

- **环形成像与参数锁定**：同心圆折射精确核 FBP 默认优先 GPU 融合预处理并保留分段路径；DAS 与可选 STFT 保留，旧 FilteredDAS 及 `maskOutOfRange` 开关已退役。多卡按 RoundIdentity 和逻辑触发序号有界配对；顺逆均从九点钟起步，电机仅联动 `direction` 且纯换向按下一物理轮生效。实时成像开启时锁定成像参数；终帧配对 PNG 经独立控制线程异步交付并与预览隔离。
- **采集、直存与诊断治理**：直存队列、`raw`/save ownership 与成像/前端链严格分离；自动保存按完整测量身份轮转、支持双通道批次确认/回滚及故障尾帧排水；生产端默认暂停 `*.dat.jsonl` 标定旁车写入而不改变原始 A/B 文件轮次边界。主页面日志框仅显示操作结果与异常/未确认提示，高频明细下沉至有界磁盘配额的诊断记录，导出具备窗口隔离与完整性校验。
- **前端零相位滤波与坏点清理**：`FrontendFilter` 保持纯通用零相位滤波器并已修正边界外推；`FrontendPreprocessor` 仅在前端滤波启用时清理克隆副本前段短窗孤立坏点，滤波关闭时严格透传，不触碰 `raw` 或直存文件。
- **冻结语义与证据边界**：轮次、超时、保存顺序和诊断定义见 `PROJECT_STATUS.md` §4。旧 `MultiPortReceiver/PacketAssemblyBuffer` 不是生产入口。Layer 2b `T_arr`、额外 trigger 与前段解调坏点的底层硬件来源、发现早退 B 及全孔径八通道正式校准保持原验证边界。

## 已验收交付

当前已验收源码及 BuildIdentity：`c6f8bc1d7396be0dc5ab9d0f8b92cda9060b7926`（`MC_410T_MultiCard` tree：`d76cbcb42a2ff8e66f4a58a97336f132d273df28`）。
此前 2026-11-07 本地交付包（`4c83ecf7b0dc0e0be8ca901ca952b7521f79393a`）及 2026-11-04 验收包（`1fb9478`）继续作为历史追溯。
本次文档收尾不会生成新二进制，也不重标旧包；后续正式交付须针对目标 exact SHA、tracked-clean 状态重新 configure/build。

## 本地工作区

本地旧 main d3054d5 含一份独有文档/开发配置提交，与已验收链分叉，保留不改；
不要 reset/rebase 或隐式接入旧 main 内容。
未跟踪文件、frozen _migration_pack 和旧 _pending_delete 保持原样，最终删除仅由用户执行。
