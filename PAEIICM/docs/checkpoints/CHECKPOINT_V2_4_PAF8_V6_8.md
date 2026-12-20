# 检查点基线：PAimage_FPGA_Minimal v2.4.0 + PAF8 v6.8

- **建立日期**：2026-12-20
- **用途**：锁定当前已通过联调与示波器波形验证的项目状态，作为后续功能开发的基准检查点。

---

## 1. Git 基线信息

| 项目 | 值 |
| --- | --- |
| 活动工作区 | `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor` |
| 分支 | `refactor/minimal` |
| 代码与固件基线提交 | `596aa3e` (`Address v2.4 review minor notes: 0x27 reason gating, pre-poll stop test, smooth chart drag`) |
| 检查点标签 | `v2.4.0-paf8-v6.8-checkpoint` |
| 冻结 v1 基线（保持未改） | `D:\Antigravity\PAEFPGAMODULE` (`v1-baseline` @ `bf63d8d`, tag `v1.14.25-baseline`) |

## 2. 已冻结产物核验

| 产物 | 路径 | 大小 (Bytes) | SHA-256 |
| --- | --- | ---: | --- |
| 上位机可执行程序 | `fpga_control\bin\PAimage_FPGA_Minimal.exe` | 655,474 | `135183F85668D37782BC782AAD30D493D0445603EF3D0CB500B2C6AE7D00A2D7` |
| 下位机固件构建包 | `fpga_control\firmware_v6_8\build\PAF8_v6_8_Windows.zip` | 740,297 | `6648FEB08AF92F31B44DD8F8393041EADCA9892929D46BA5CBAA970349DD7374` |

## 3. 已完成并封板的功能里程碑

全部前期改动已标记为 **已完成**：

1. **v2.0–v2.2 单电机精简重构**（见 `MINIMAL_REFACTOR_PLAN.md`、`EXECUTION_RECEIPT.md`）
   - 纯 C++17 核心库 `paf8_core` 与 Qt 6 界面解耦，`%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json` 独立持久化，`core/MultiAxisReference.h` 以 `#if 0` 保留三电机架构参考。
   - 三态异步连接按钮（未连接/连接中/已连接）、运行区三按钮（开始运行、统一停止运行、离线检查并自动保存）、单电机环形扫描（`DIR0 J3-19` 高电平顺时针/低电平逆时针；`N=0` 连续、`N>0` 有限）。
2. **v2.3 独立通道开关、激光器预热与 `PAF8 v6.8` 无电机固件**（见 `V2_3_ENHANCEMENT_PLAN.md`、`V2_3_EXECUTION_RECEIPT.md`）
   - 移除频率自动锁定，6 路可见输出通道独立配置频率。
   - 新增电机、激光器（含 `Laser 1` / `Laser 2` 成对启用）、DAQ 三个独立总开关；全局轮数统一由 `N`/`P` 控制。
   - 新增 64 位硬件定时激光器预热（以活跃激光器最晚首 Q 沿为基准对齐周期），及 `v1 -> v2` 安全配置迁移。
   - `PAF8 v6.8` 固件支持无电机模式（`scan_axis==255 && return_axis==255 && length==54 && enable_mask[2:0]==3'b000`）。
3. **触发与方向引脚驱动电流升级 (`8 mA -> 16 mA`)**（提交 `a9c9714`）
   - `firmware_v6_8/constraints/paf8_top.xdc` 中 `pulse_out[0..7]` 与 `motor_dir[0..2]` 升级为 `DRIVE 16`（`SLEW SLOW`），其余板载引脚维持 `DRIVE 8`。
4. **v2.4 蜂鸣器策略、时序图鼠标交互与中途停止计数同步**（见 `V2_4_REFINEMENT_PLAN.md`、`V2_4_EXECUTION_RECEIPT.md`）
   - 蜂鸣器单次鸣响缩短至 `30 ms`，新增 `0x27` 命令与上位机“仅故障/急停报警”开关（支持运行中切换）。
   - 时序预览移除顶部按钮栏与起止输入框，改为纯鼠标光标锚定横向滚轮缩放、左键横向拖动、双击恢复全览。
   - 修复主动停止已确认运行后末帧 `IDLE` `STATUS` 丢弃导致的实测计数滞后问题。

## 4. 验证范围与待实机挂载备忘

| 验证项 | 当前状态 | 说明 |
| --- | --- | --- |
| 上位机离线编译与单测 / UI 自检 | 已通过 | `paf8_core_tests`、`--test-ui`、PowerShell 5.1/7 双脚本构建通过 |
| `PAF8 v6.8` 固件 + 控制端 + 采集卡实机联调 | 已通过（用户实测确认） | `PAimage_FPGA_Minimal.exe` 与采集程序 `PAimageReceiverDiagnostics.exe` 联调通过 |
| 电机与两台激光器触发信号波形 | 已通过（用户示波器确认） | 示波器实测各通道触发波形正常 |
| 物理电机带载联调 | 暂未接入实机（留待后续） | 触发与方向波形已示波器确认，接入电机后复核实际转向与步距 |
| 物理 Laser 1 / Laser 2 带载联调 | 暂未接入实机（留待后续） | 外触发、Q 开关及预热波形已示波器确认，接入激光器后复核光强稳定时间 |

## 5. 基于本检查点继续开发或回退

- 查看本检查点状态：`git show v2.4.0-paf8-v6.8-checkpoint --stat`
- 从本检查点拉出新开发分支：`git checkout -b <new-branch> v2.4.0-paf8-v6.8-checkpoint`
- 对比后续改动与本基线差异：`git diff v2.4.0-paf8-v6.8-checkpoint`
