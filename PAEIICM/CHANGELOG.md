# Changelog — PAEIICM

本文件采用 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/) 风格，版本号遵循语义化版本（SemVer `MAJOR.MINOR.PATCH`）。Git 标签统一使用 `paeiicm/vX.Y.Z` 前缀。

## [1.0.0] - 2026-12-20

首个独立入库 `PAERealtimeImaging` 仓库（分支 `control/paeiicm`，目录 `PAEIICM/`）的正式版本。功能基线对应本地重构检查点 `v2.4.0-paf8-v6.8-checkpoint`，配套固件为 `PAF8 v6.8`。

### Added
- **工程独立化与版本管理**：
  - 独立顶层目录 `PAEIICM/` 与模块本地 `.gitignore`，不修改主采集工程及仓库根目录文件；
  - 引入单源 SemVer 版本管理，CMake 自动生成 `VersionInfo.h`、`app.rc` 与带版本可执行文件 `PAEIICM_v_1_0_0.exe`；
  - 主窗口标题自动展示 `PAEIICM v1.0.0 (<7位SHA>[-dirty])`，新增 `--version` 命令行查询；
  - 独立配置路径 `%LOCALAPPDATA%\PAEIICM\config.json`（首次缺失时自动只读继承 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`）。
- **单电机精简架构与纯 C++ 核心库 (`paf8_core`)**：
  - `core/` 零 Qt 依赖静态库 + Qt 6 Widgets 界面层；`core/MultiAxisReference.h` 以 `#if 0` 保留三轴设计参考；
  - 三态异步连接按钮（未连接/连接中/已连接）、运行区三按钮（开始运行、统一停止运行、离线检查并自动保存）；
  - 单电机环形扫描（`DIR0 J3-19` 高电平顺时针/低电平逆时针；`N=0` 连续、`N>0` 有限）。
- **独立输出开关与 64 位硬件定时激光预热**：
  - 电机、激光器（支持 `Laser 1` [Ch3/4] / `Laser 2` [Ch5/6] 成对勾选）、DAQ 三开关独立控制；6 路可见通道独立设置频率；
  - 64 位硬件定时激光预热（以活跃激光器最晚首 Q 沿起算并向上对齐基准周期）；
  - `PAF8 v6.8` 固件新增无电机运行模式（兼容 `v6.7` 带电机模式）。
- **硬件驱动增强、蜂鸣器策略与交互优化**：
  - `PAF8 v6.8` 将 `pulse_out[0..7]` 与 `motor_dir[0..2]` 驱动电流由 `8 mA` 升级至 `16 mA`（`SLEW SLOW`）；
  - 蜂鸣器鸣响缩短至 `30 ms`，新增 `0x27` 仅故障/急停报警模式与上位机运行中动态切换开关；
  - 时序预览升级为纯鼠标交互（光标锚定横向滚轮缩放、左键横向拖动、双击恢复全览）；
  - 修复主动停止已确认运行后丢弃末帧 `IDLE` `STATUS` 导致的实测计数滞后问题。

### Verified
- 上位机离线编译、固件静态检查、`paf8_core_tests`、`--version`、`--test-ui` 全量通过；
- `PAF8 v6.8` 固件 + 控制端 + 采集卡（`PAimageReceiverDiagnostics.exe`）实机联调通过；
- 电机与两台激光器触发信号波形经示波器验证正常（物理电机与物理激光器待后续带载挂载复核）。
