# PAEIICM 历史与过程文档归档索引

本目录存放 `PAEIICM v1.0.0` 正式定版之前的检查点、重构设计方案、独立复核报告、执行回执与离线 UI 截图，供跨电脑续作与设计回溯参考。
日常上手请优先阅读上一级目录的 [README.md](../README.md)、[PROJECT_STATUS.md](../PROJECT_STATUS.md)、[HANDOFF.md](../HANDOFF.md) 与 [BUILD_STANDARD.md](../BUILD_STANDARD.md)。

## 目录分类

### 1. v1.x 演进方案与回执 (`plans/`)
- **`v1.1.0` 功能与体验优化（串口下拉/热插拔、首路 CLK 预热、P1/P2 优化）**：
  - [PAEIICM_ENHANCEMENT_PLAN.md](plans/PAEIICM_ENHANCEMENT_PLAN.md)
  - [PAEIICM_ENHANCEMENT_REVIEW.md](plans/PAEIICM_ENHANCEMENT_REVIEW.md)
  - [PAEIICM_ENHANCEMENT_RECEIPT.md](plans/PAEIICM_ENHANCEMENT_RECEIPT.md)

### 2. 检查点基线 (`checkpoints/`)
- [CHECKPOINT_V2_4_PAF8_V6_8.md](checkpoints/CHECKPOINT_V2_4_PAF8_V6_8.md) — 上位机 v2.4 + `PAF8 v6.8` 联调与示波器波形确认后的封板检查点（即 `PAEIICM v1.0.0` 的来源基线）。

### 3. 分阶段重构过程文档 (`history/`)
- **`history/v1_handoff/`**（第一版独立控制程序交接与初始验证）：
  - [HANDOFF_V1.md](history/v1_handoff/HANDOFF_V1.md) — 早期交接文档（原 `HANDOFF.md`）
  - [VERIFICATION_CHECKLIST.md](history/v1_handoff/VERIFICATION_CHECKLIST.md) — 第一版验证清单
  - [VERIFICATION_RECEIPT.md](history/v1_handoff/VERIFICATION_RECEIPT.md) — 第一版验证回执
- **`history/v2_0_minimal_refactor/`**（单电机极简重构与 `paf8_core` 解耦）：
  - [MINIMAL_REFACTOR_PLAN.md](history/v2_0_minimal_refactor/MINIMAL_REFACTOR_PLAN.md)
  - [MINIMAL_REFACTOR_REVIEW.md](history/v2_0_minimal_refactor/MINIMAL_REFACTOR_REVIEW.md)
  - [EXECUTION_RECEIPT.md](history/v2_0_minimal_refactor/EXECUTION_RECEIPT.md)
- **`history/v2_3_switches_warmup/`**（电机/激光/DAQ 独立开关、64 位预热与 `PAF8 v6.8` 无电机固件）：
  - [V2_3_ENHANCEMENT_PLAN.md](history/v2_3_switches_warmup/V2_3_ENHANCEMENT_PLAN.md)
  - [V2_3_ENHANCEMENT_REVIEW.md](history/v2_3_switches_warmup/V2_3_ENHANCEMENT_REVIEW.md)
  - [V2_3_EXECUTION_RECEIPT.md](history/v2_3_switches_warmup/V2_3_EXECUTION_RECEIPT.md)
- **`history/v2_4_buzzer_timing_telemetry/`**（`16 mA` 驱动、`30 ms`/`0x27` 蜂鸣器、鼠标时序图与停机末帧计数修复）：
  - [V2_4_REFINEMENT_PLAN.md](history/v2_4_buzzer_timing_telemetry/V2_4_REFINEMENT_PLAN.md)
  - [V2_4_REFINEMENT_REVIEW.md](history/v2_4_buzzer_timing_telemetry/V2_4_REFINEMENT_REVIEW.md)
  - [V2_4_EXECUTION_RECEIPT.md](history/v2_4_buzzer_timing_telemetry/V2_4_EXECUTION_RECEIPT.md)

### 4. 离线界面截图存证 (`evidence/`)
- `evidence/v2_3_screenshots/` — v2.3 离屏渲染验收截图（16 张 PNG）。
