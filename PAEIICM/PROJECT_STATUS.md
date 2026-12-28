# PAEIICM 当前项目状态

## 2026-12-28 集成工作树的 DAQ 停机脉冲补完与 STOP 排空等待（`6793171`）

`codex/fpga-ui-layout-polish-20261221-212645` 的源码与测试提交 `6793171`（已推送至远端，版本保持 v1.1.0 与 `PAF8 v6.8`）针对中途停止截断 DAQ 脉冲引发多卡序号偏置的问题，同步更新了控制端与固件 RTL：

- **固件 RTL 与仿真（`firmware_v6_8/rtl/paf8_channel.sv`、`paf8_core.sv`、`sim/tb_paf8_core.sv`、`tb_paf8_nested.sv`）**：`paf8_channel` 新增参数 `FINISH_PULSE_ON_STOP` 与 `DRAIN_HIGH` 状态及 `hard_stop` 输入；在 `paf8_core` 中仅对 DAQ 通道（`g==7`）开启 `FINISH_PULSE_ON_STOP=1'b1`，正常 `STOP` 时若 DAQ 脉冲正处高电平则完整输出完当前高电平再回 `IDLE`（`FAULT` 仍经 `hard_stop` 立即拉低）。上述改动已完成 RTL 仿真验证，若需固化至板端需按 `firmware_v6_8/BUILD_AND_FLASH.md` 重新综合烧录。
- **上位机核心库（`core/FpgaController.{h,cpp}`、`core/SerialTransport.{h,cpp}`、`tests/CoreTests.cpp`）**：新增 `SerialTransport::exchangeWithTimeout()` 与 `STOP` 脉冲排空忙等待（按 `stopDaqWidthTicks_` 兼容 `STOP` 期间的短时排空响应，并补齐 `SimulatedPaf8Firmware::setStopDrainBusyReplies` 回归）；`paf8_core_tests` 与主程序集成串行回归全部通过，且用户已在联合采集卡与示波器实机测试中确认无阻塞点。

## 2026-12-26 集成工作树的共享预热修订

`codex/fpga-ui-layout-polish-20261221-212645` 的源码与测试提交 `964eb6e` 保持 v1.1.0 和 PAF8 v6.8。独立端未增加复位控件。双端仅接受 1–85 整数秒，5.0 合法，5.01 报错。旧版结构有效但无法编译的配置保留全部原字段，修正并通过离线检查前阻止启动和覆盖，包括蜂鸣器单项回写。

预热从最早 CLK 起算，正式窗口前只有 CLK 有效。纯激光模式不等待。双路等周期按基准周期和完整交替周期的最小公倍数对齐，逐路检查 Q 首沿 32 位上限。0.1 / 25.1 ms 偏移样例得到 B = 5.050 s，Q1 与 Q2 分别在 5.050260 s 和 5.075260 s。4399 发为 2200 / 2199，4400 发为 2200 / 2200。

`pwsh -NoProfile -File .\tools\build.ps1 -Test` 核心和浅色 UI 自测通过，`nm -C build/release/libpaf8_core.a` 无 Qt 符号。W1–W3 含 516 组双激光模拟与提前 Q 保护停机。波形及实际出光待实机核验。

> 以下为独立发布基线记录。更新时间：2026-12-20（UTC+8）。分支：`control/paeiicm`；当前发布基线：`v1.1.0`（标签 `paeiicm/v1.1.0`）；构建规范见 [BUILD_STANDARD.md](BUILD_STANDARD.md)。

## 1. 发布基线结论

`PAEIICM v1.1.0`（在 `v1.0.0` 基线上完成本轮 9 项功能与体验改进：C1 串口下拉/热插拔、C2 首路 CLK 预热基准、P1-1~P1-4 前后端效率与状态可视化、P2-5~P2-7 时序游标/超时缓存/表格提示；零下位机 `PAF8 v6.8` 固件改动）已完成：
- 上位机纯 C++17 核心库 `paf8_core` 与 Qt 6 界面层双壳离线编译、核心单测、离屏 UI 回归及独立子代理审计通过；
- 用户已使用候选构建 `63e63dc`（`PAEIICM_v_1_0_0.exe`，SHA-256 `84FF05BB13820FA9C082A585FE3DD9178694C4722DC602C5AEA335C013DC7A6D`）完成与采集卡（`PAimageReceiverDiagnostics.exe`）联动实测及示波器波形观察，暂未发现阻塞点；
- `PAEIICM v1.1.0` 正式定版并重新干净构建 `PAEIICM_v_1_1_0.exe`。

物理电机与两台物理激光器暂未实际挂载带载运行，待后续接入硬件后补充复核。

## 2. 验证状态矩阵

| 验证项 | 当前状态 | 证据 / 说明 |
| --- | --- | --- |
| 上位机离线编译（`-Wall -Wextra -Werror`） | 已通过 | PowerShell 5.1（`cmd /c build.cmd -Test`）与 PowerShell 7（`build.ps1 -Test`）零警告；`paf8_core` 零 Qt 符号、无 `Qt6SerialPort.dll` |
| 核心协议/状态机单测 (`paf8_core_tests`) | 已通过 | 覆盖 A1–A8 首 CLK 预热矩阵、串口合并校验、原子 `revision_`、`START` 计划摘要、读超时缓存、停机计数与 `0x27` |
| 离屏 UI 回归 (`--test-ui`) 与 `--version` | 已通过 | 覆盖串口下拉与 250 ms 热插拔防抖、双错误隔离与保视口、非 `fast` 防抖、密集绘图像素等价、4 列计划计数与正式窗口计时、游标/快捷跳转与动态 Tooltip |
| 固件静态规则与 FSBL 校验 (`check_firmware.ps1`) | 已通过 | 7 RTL + 8 testbench + `zynq_fsbl.elf` SHA-256 校验通过（本轮固件零改动） |
| `PAF8 v6.8` 固件 + 控制端 + 采集卡实机联调 | 已通过（用户实测确认） | `v1.0.0` 及本轮 `63e63dc` 实测联动采集卡无阻塞点 |
| 电机与两台激光器触发信号波形 | 已通过（用户示波器确认） | `v1.0.0` 及本轮 `63e63dc` 示波器观察触发波形正常 |
| 物理电机带载实机测试 | 待挂载复核 | 接入电机后核验 `J3-19` 实际顺/逆时针转向与步距 |
| 物理 Laser 1 / Laser 2 带载实机测试 | 待挂载复核 | 接入激光器后核验实际光强稳定时间与预热窗口设置 |

## 3. 冻结语义（后续迭代不可静默破坏）

1. **核心与 UI 解耦**：`core/`（`paf8_core`）严禁引入任何 Qt 头文件、文件 I/O 或手写 JSON（仅链接 Win32 系统库 `kernel32`、`setupapi`、`advapi32`）；所有持久化留在 `ui/ConfigStore.*`，便于未来直接链接进 `MC_410T_MultiCard/delivery`。
2. **三开关独立控制**：电机（Ch0 + DIR0）、激光器（总开关 + `Laser 1` [Ch3/4] / `Laser 2` [Ch5/6] 成对勾选）、DAQ（Ch7）三者独立。无电机模式仅允许在 `PAF8 v6.8` 运行（`scan_axis==255 && return_axis==255 && length==54 && enable_mask[2:0]==3'b000`），`v6.7` 上发帧前拦截。
3. **全局轮数与单电机方向**：总轮数由 `N`（STEP 总数）与 `P`（每周期 STEP 数）共同决定：`N=0` 连续运行，`N>0` 运行 `ceil(N/P)` 个基准周期。环形扫描 `DIR0 (J3-19)` 高电平顺时针、低电平逆时针。
4. **64 位硬件定时预热**：以 FPGA 接受 START 为零点，取已启用激光器最早的首个外触发 CLK 沿为 R。将 R 加上请求等待时间（向上取整至至少 1 tick）后，向上对齐到基准周期的整数倍，得到正式窗口起点 B。实际等待为 B − R，STEP 和 DAQ 在 B 后按各自延迟输出。双激光首沿错开时，较晚一路等待更短。定时到达不代表实测光强已稳定。
5. **串口解析与热插拔**：下拉选中仅取 `UserRole`；手输整串严格匹配 `^[Cc][Oo][Mm][1-9][0-9]*$`（拒绝带后缀/前导零/描述）；刷新与热插拔不擅自覆盖已选端口，不触发时序重编译或视口重置；枚举失败保留上次可信列表不误报批量拔出。
6. **蜂鸣器策略 (`0x27`)**：单次鸣响 `30 ms`；勾选“仅故障/急停报警”后支持运行中动态切换，且在运行中停止、断开、关窗、保护停机、板端故障或拒帧时仍会鸣响；仅收到 `0xAF reason==3` 时锁存“固件不支持 `0x27`”。
7. **时序预览交互**：无顶部按钮栏和起止输入框；支持鼠标光标锚定纯横向滚轮缩放（纵轴 7 通道高度不变）、左键横向拖动（拖出垂直区域不中断）、双击复位全览、悬停时间游标读数及绘图区右键快捷定位（全览 / 首周期 / 预热边界 B）。
8. **计划摘要与中途停止计数同步**：计划摘要仅在本地 `START (0x22)` ACK 确认进入 `Running` 同次发布（门控拒绝、启动中断/拒帧/超时、重连与接管均不发布）；仅在已确认 `Running` 状态下主动停止且未重开串口、且 `runId` 与 `connectionGen` 匹配时发布停机后最终 `IDLE` `STATUS` 帧。
9. **驱动强度约束**：`firmware_v6_8/constraints/paf8_top.xdc` 中 `pulse_out[0..7]` 与 `motor_dir[0..2]` 保持 `DRIVE 16` + `SLEW SLOW`，其余板载信号维持 `DRIVE 8` + `SLEW SLOW`。

## 4. 分支角色与下一步规划

- **当前分支**：`control/paeiicm`（基点 `origin/main @ cb04e9f`），作为 `PAEIICM` 长期独立维护分支，所有改动严格收敛在 `PAEIICM/` 目录内。
- **远期合入条件**：当决定将控制模块（`paf8_core` 或完整控制面板）集成入采集程序 `MC_410T_MultiCard/delivery` 时，再规划 `control/paeiicm` 与 `main` 的正式整合方案；在此之前保持零交叉修改。
- **后续开发重点**：
  1. 接入物理电机与两台物理激光器完成带载实机验收；
  2. 基于 `v1.1.0` 响应实机使用反馈并按 SemVer 继续演进；
  3. 评估并实施 `paf8_core` 向 `PAimageReceiverDiagnostics` 的嵌入式集成。
