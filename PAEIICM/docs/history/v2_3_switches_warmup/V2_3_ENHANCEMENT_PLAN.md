# 执行代理作业指导书：单电机独立控制程序 v2.3 功能增强与 `PAF8 v6.8` 固件准备（v2.3.1 复核修订版）

> **致执行代理（Execution Agent）**：本文档已完整整合用户决策（Q1–Q4）与 [V2_3_ENHANCEMENT_REVIEW.md](./V2_3_ENHANCEMENT_REVIEW.md) 全部复核修订（R1–R3 及增补验收项 A01–A09）。起始代码基线为 `refactor/minimal@1fa643e`。请严格按 **红线约束 → 分阶段里程碑 → 验收矩阵（E01–E10 + A01–A09）→ 交付回执** 执行；仅遇不可恢复的外部阻塞时停止汇报。

---

## 0. 执行基线、红线与工具链边界（MUST / MUST NOT）

### 0.1 路径权限边界

| 路径 | 权限 | 说明 |
|---|---|---|
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\fpga_control\` | **唯一可写目录** | 分支 `refactor/minimal`（起点 `1fa643e`）。含上位机 `core/`, `ui/`, `tests/`, `resources/`, `tools/` 及新建固件工作目录 `fpga_control\firmware_v6_8\` |
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\src\`、`\tests\`、`fpga_control\src\` | **禁止修改 / 删除** | 保持上层旧目录与已留存的 `fpga_control\src\` 原样不动 |
| `D:\Antigravity\PAEFPGAMODULE`（主工作树） | **严格冻结** | 分支 `v1-baseline`（`bf63d8d`）。严禁修改任何文件；旧版 `fpga_control\bin\PAimage_FPGA.exe`（`1,360,351` bytes）必须完好 |
| `Z:\scz\正点原子\上位机`、`Z:\scz\正点原子\下位机\PAF8_v6.7_20261210`、`D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` | **严格只读** | 仅允许只读拷贝固件源码至 `fpga_control\firmware_v6_8\`，严禁任何写入 |
| `C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini` | **严禁读写** | 所有测试与截图必须通过 `--config <temp_path>` 重定向至 `%TEMP%` 沙箱 |

### 0.2 工具链与诚实边界声明
- **本机上位机工具链**：
  - Qt 6.8.0 MinGW：`D:\Qt\Qt6.8.0\6.8.0\mingw_64`
  - CMake：`D:\Qt\Qt6.8.0\Tools\CMake_64\bin\cmake.exe`
  - Ninja：`D:\Qt\Qt6.8.0\Tools\Ninja\ninja.exe`
  - MinGW g++：`D:\Qt\Qt6.8.0\Tools\mingw1310_64\bin`
  - 保持 `-Wall -Wextra -Werror` 零警告；PowerShell 启动 GUI 进程必须使用 `Start-Process -Wait -PassThru`。
- **下位机工具链现状**：
  - 本机**未安装 Vivado / `bootgen` / `iverilog` / `verilator`**。
  - 执行代理在本机完成 `fpga_control\firmware_v6_8\` 的全部 RTL 改动、Testbench 更新、脚本适配与 `BUILD_AND_FLASH.md`，在回执中严格分列 **静态复核**、**本机离线执行**、**待 Vivado 机器执行**、**待实机验证**；**严禁编造仿真/综合结果，严禁在无实机证据时将“预热期间电机与采集均不动作”标为实机通过**。

### 0.3 禁止反模式清单
1. `paf8_core` 必须保持纯 C++17、零 Qt、零文件 I/O、零手写 JSON；配置持久化放于 `ui/ConfigStore`（`QJsonDocument` + `QSaveFile`）。
2. `SimulatedPaf8Firmware` 必须按 `paf8_core.sv`（`v6.7` / `v6.8` 双规则）独立解码并逐拍推进，严禁复用 `Paf8Protocol::compile()` 推导逻辑。
3. 严禁用虚拟 STEP / 空置通道占位代替无电机模式；无电机模式必须通过 `PAF8 v6.8` 严格封死 `enable_mask[2:0] == 3'b000`。
4. 空白或非法输入（步数 `N`、每周期步数 `P`、生效中的预热时间 `W`、通道频率/脉宽/延迟）绝不静默转 `0`；**但灰显未生效的预热输入框残留非法文本不得阻断纯电机或未勾预热的合法启动**。
5. 有限模式下任何启用通道容不下首脉冲（或选中激光在正式窗口 `[B, sequenceEnd]` 内无完整触发）时离线直接拒绝，严禁下发 `count = 0`。
6. 旧配置 `v1 → v2` 迁移**绝不静默补开 Q**，也**绝不静默改变锁频下的实际运行频率**。
7. 保留 `v2.2` 已验证的全部安全特性（7 态状态机、抢占式 `STOP`、`Connecting` 停机不误锁、`Uncertain` 锁定原口、未连接直接急停、写盘失败阻止启动、单元格未失焦提交）。

---

## 1. 已确认需求决策（来自本会话用户明确拍板）

> **需求确认记录**：用户在本会话（2026-12-19 18:41 & 19:04）明确确认以下全部条目（均属启动前配置，运行中不支持热切换开关，保持停止/急停可用）：

1. **移除锁频对齐**：砍掉“锁定电机 1 和 DAQ 周期频率至最高 Q”功能（删除 `lockToQ` 与 `checkLockToQ`），6 路输出通道表格频率全部独立自由编辑。
2. **Q1（方案 B）**：修改下位机源码升级至 **`PAF8 v6.8`**，正统支持无电机运行（`scan_axis = 255` 且硬件强制 `enable_mask[2:0] == 3'b000`）；上位机同时兼容连接 `v6.7` 与 `v6.8`，在 `v6.7` 上禁止无电机启动并提示升级 SD 卡 `BOOT.bin`。
3. **Q2（全局步数控制）**：无论电机开关是否开启，全局每轮周期数/触发数统一由输入的 `电机 STEP 总数 N（0 = 连续）` 与 `每周期 STEP 数 P` 控制（`N = 0` 全局连续；`N > 0` 全局周期数 `G = 1 + (N - 1) / P`）。
4. **Q3（三大独立开关）**：左侧提供 **`电机开关`**、**`激光器开关`**（旁排 `Laser 1`、`Laser 2`）、**`DAQ 开关`** 三个独立开关；摘要首行显式列出当前实际启用的物理输出（如 `实际输出：电机 1 + 激光 1 + DAQ` 或 `实际输出：仅激光 1（无电机、无 DAQ）`），防止用户关电机或关激光时忽略 `DAQ` 仍处于开启状态而多发 `Ch7`。
5. **Q4（Clock 与 Q 联动）**：每组激光器的外触发（Clock）与 Q **强制联动同步开或同步关**（`Laser 1` 控 `Ch3 + Ch4`，`Laser 2` 控 `Ch5 + Ch6`）；右侧输出通道表格取消可单独点击的“启用”复选框，改为只读状态列 `已启用 / 已关闭`，彻底消除两套开关冲突。
6. **激光器预热**：新增 **`激光器预热`** 勾选框 + **`预热时间 (s)`** 输入框（默认 `5 s`，范围 `(0, 3600]`），通过 FPGA 64 位硬件延迟实现“先仅由选中激光触发满预热时长，再启动电机扫描与 DAQ 采集，全程激光不重启”。明确注明：**定时到达仅表示已等待满设定时长，不能代替传感器证明光强已稳定**。

---

## 2. 下位机 `PAF8 v6.8` 精确改动规格（`fpga_control/firmware_v6_8/`）

### 2.1 创建独立固件源码目录
从只读 `Z:\scz\正点原子\下位机\PAF8_v6.7_20261210` 拷贝至 `fpga_control/firmware_v6_8/`：
- `rtl/`（全部 7 个 `.sv` 文件）、`constraints/paf8_top.xdc`、`sim/`（全部 8 个 `tb_*.sv`）、`scripts/`、`README.md`、`FPGA_INTERFACE.md`；
- `persistent/zynq_fsbl.elf`（拷贝后核实 SHA-256 精确为 `e69bc124d76f6eeecaebd1ff6a5fb354576f41937571d61b0c6458762a8eb569`）。

### 2.2 `rtl/paf8_core.sv` 逐行精确改动（整合 R1 封死电机输出漏洞）

对照 `PAF8_v6.7_20261210/rtl/paf8_core.sv`：

1. **修复 `scan_axis = 255` 位宽截断（原 L114–117）**：
   ```verilog
   paf8_scan_direction scan_direction(.clear(config_fire),.clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire || state==FAULT),
     .enable(scan_axis<3 && enable_mask[scan_axis[1:0]]),
     .delay_ticks(delay[scan_axis[1:0]]-dir_setup),
     .inner_stride(scan_duration+inner_gap[scan_axis[1:0]]),.outer_stride(scan_duration+outer_gap[scan_axis[1:0]]),
     .inner_count(inner_count[scan_axis[1:0]]),.outer_count(outer_count[scan_axis[1:0]]),.reversed(scan_reversed));
   ```
2. **严格封死无电机模式下的电机使能与非法报文长度（原 L122–127、L187–189、L326 — 落实 R1）**：
   - 无电机分支必须同时满足：
     ```verilog
     wire scan_none = (payload[37] == 8'd255);
     wire no_motor_motion_valid = scan_none && (length == 54) &&
                                  (payload[4] == 8'd255) &&
                                  (enable_mask[2:0] == 3'b000);
     ```
   - 有电机分支保持原 `v6.7` 全部校验不变（`!scan_none && payload[37] < 3 && enable_mask[payload[37]] && dir_setup != 0 && delay[payload[37]] >= dir_setup && scan_duration != 0 && (return_axis == 255 || ...)`）；
   - 合并条件：
     ```verilog
     wire motion_valid = ({payload[3],payload[2],payload[1],payload[0]} == run_id) &&
         (no_motor_motion_valid || (!scan_none && /* 原有 v6.7 完整有电机 + return 校验 */));
     ```
   - 确认效果：当 `scan_axis == 255` 时，**仅允许 `length == 54`、且 `enable_mask[2:0] == 3'b000`、且 `return_axis == 255`、且 `candidate_run_end != 0 && !candidate_run_end[63]`**；凡是 Ch0/1/2 任一使能（如 `enable_mask=0x19/0x1A/0x1C`）、或发 `46B/62B/78B`、或 `return_axis != 255`，**全部返回 `0xAF` 拒绝，后续 `START` 亦失败，硬件绝对零 STEP 输出**！
   - 同时 `grouping_valid` 在 `length == 54` 时恒为 `1`，`L259` 自动将 `motor_group_size[0..2]` 与 `motor_group_gap[0..2]` 清零。
3. **升级 `CAPS` 版本为 `6.8`（原 L316）**：
   - `response[7] = 6; response[8] = 8;`。
   - 保持 `config_valid`、`AUX`、`STOP`、`STATUS`、`laser_active` 等其余逻辑 100% 向后兼容 `v6.7`。

### 2.3 固件 Testbench 与脚本升级
- **`sim/tb_paf8_core.sv`**：
  - `CAPS` 断言更新为 `major=6, minor=8`；
  - 新增 A03 反例组（每例从全新 `CONFIG` 开始，断言 `MOTION` 返 `0xAF`、`START` 失败、零 STEP）：
    1. `enable_mask = 0x19`（Ch0 误使能）+ 54B `MOTION (255, 255)`；
    2. `enable_mask = 0x1A`（Ch1 误使能）+ 54B `MOTION (255, 255)`；
    3. `enable_mask = 0x1C`（Ch2 误使能）+ 54B `MOTION (255, 255)`；
    4. `enable_mask = 0x18` + **46B / 62B / 78B** `MOTION (255, 255)`；
    5. `enable_mask = 0x18` + 54B `MOTION (scan_axis=255, return_axis=1)`；
  - 新增正例组：
    1. 合法 54B 纯激光有限运行（`enable_mask=0x18`）精确完成进 `DONE`，且 `pulse_out[2:0]`、`motor_dir` 全程空闲；
    2. 合法 54B 纯激光连续运行（`count=0`）越过 `run_end` 后仍运行，直到 `STOP`；
    3. 64 位预热延迟逐拍边界校验（含短周期精确边界 + 单独验证 `delay_hi != 0` 装载与低 32 位借位逻辑，在注释标明仿真加速方式）；
    4. 既有 `v6.7` 有电机分组用例全部保留通过。
- **构建脚本更新**：将 `scripts/create_project.tcl`、`scripts/bootbin.bif`、`scripts/run_checks.ps1`、`scripts/build_boot.ps1` 中的 `paf8_v6_7.bit` 全部更新为 `paf8_v6_8.bit`，并编写 `firmware_v6_8/BUILD_AND_FLASH.md` 记录 Vivado 2020.2 机器上的 3 步构建与 SD 卡更新步骤。

---

## 3. 上位机核心库（`core/`）精确改动规格

### 3.1 `core/FpgaConfig.h` / `.cpp`
```cpp
namespace paf8
{
struct Switches
{
    bool motor = true;    // Ch0 (电机 1, J3-17)
    bool laser = true;    // 激光总开关
    bool laser1 = true;   // Laser 1 (Ch3 + Ch4 联动)
    bool laser2 = false;  // Laser 2 (Ch5 + Ch6 联动)
    bool daq = true;      // Ch7 (DAQ_SYNC, J3-21)
};

struct Warmup
{
    bool enabled = false;
    double seconds = 5.0; // 输入秒数 W；生效时要求 0 < W <= 3600
};

struct Channel
{
    bool activeLow = false;
    double frequencyHz = 10.0, widthUs = 20.0, delayUs = 100.0;
};

struct Motor
{
    uint32_t stepsPerCycle = 1;
    uint32_t totalSteps = 1000; // 全局每轮步数/周期基数 N；0 = 连续运行
    bool clockwise = true;      // true: DIR0 高(顺时针); false: DIR0 低(逆时针)
};

struct ControlConfig
{
    std::string port = "COM3";
    Switches switches;
    Warmup warmup;
    Motor motor;
    std::array<Channel, 8> channels{};

    static ControlConfig makeDefault();
    bool channelActive(int g) const;
    // g==0: switches.motor
    // g==3||g==4: switches.laser && switches.laser1
    // g==5||g==6: switches.laser && switches.laser2
    // g==7: switches.daq
    // 其余: false
};
} // namespace paf8
```
- 删除 `lockToQ` 和 `lockedHz()`。

### 3.2 `core/Paf8Protocol.h` / `.cpp`（整合 R1 DIR 清零 + R3 预热边界严格数学定义）

1. **数据结构升级**：
   - `Pulse::delay` 升级为 **`uint64_t`**；
   - `struct CapsInfo { uint8_t major = 0, minor = 0; };`
   - `Compiled` 新增字段：
     - `uint64_t warmupBoundaryTicks = 0;`（实际生效的预热结束边界 `B`，单位 20 ns tick；关闭或无等待对象时为 `0`）
     - `uint64_t laserRefTick = 0;`（所选激光组最后启动的首 Q 时刻 `Tref`）
     - `uint32_t baseCycleTicks = 0;`
     - `bool hasMotor = true;`
     - `bool hasDaq = false;`
     - `bool hasLaser = false;`
     - `bool asyncRates = false;`（当启用通道间存在不同频率，如电机/DAQ 与启用 Q 周期不等时为 `true`，供 UI 显式标注“异步频率运行”）
     - `bool requiresV68() const { return !hasMotor; }`
2. **`CAPS` 校验双版本（`v6.7` & `v6.8`）**：
   - `CapsInfo checkCaps(const Bytes &response)` 严格校验 14 字节：`[0..3]=="PAF8"`, `major==6`, **`minor==7 || minor==8`**, `clockHz==50,000,000`, `pinMap==1`, `pulses==8`, `dirs==3`, `flags==0xFF`。
3. **预热计时起点与边界 `B` 的冻结公式（落实 R3，绝不混用预期）**：
   - **起算点冻结定义**：以 `START` 为时间零点，以**每个已选中激光组的 Q 通道首脉冲绝对延迟**作为出光参考时刻；`Tref = max(baseDelay[q] for active q ∈ {4, 6})`（文档与摘要明确注明以首 Q 沿起算）。
   - **预热生效条件**：`warmupActive = switches.laser && warmup.enabled && (switches.motor || switches.daq)`。
   - **输入换算（向上取整，防少等）**：
     - 仅当 `warmupActive == true` 时强校验 `std::isfinite(warmup.seconds) && warmup.seconds > 0.0 && warmup.seconds <= 3600.0`（未生效时不因灰显区残留文本阻断合法模式！）；
     - `uint64_t wTicks = std::max<uint64_t>(1ULL, uint64_t(std::ceil(warmup.seconds * double(kClockHz))));`
     - `uint64_t tMin = Tref + wTicks;`（防 64 位溢出）；
     - **基准周期 `baseCycleTicks`**：有电机取 `motorCycleTicks`；无电机有 DAQ 取 `period[7]`；纯激光取 `min(active Q periods)`。
     - **对齐边界 `B`**：
       - 若启用了电机或 DAQ，且所有启用 Q 与 `baseCycleTicks` 同周期：`B = ((tMin + baseCycleTicks - 1ULL) / baseCycleTicks) * uint64_t(baseCycleTicks)`（保证 `B >= tMin` 且正式期与激光 Q 保持原相位偏移）；
       - 若存在异频（`asyncRates == true`）：仍取 `B = ((tMin + baseCycleTicks - 1ULL) / baseCycleTicks) * uint64_t(baseCycleTicks)`，同时置 `out.asyncRates = true`，**UI 摘要明确提示“异步频率模式（电机/DAQ 与激光异频，仅按基准周期对齐等待边界 B，后续周期不锁相）”**。
     - 若 `warmupActive == false`：`B = 0`。
   - **64 位通道延迟写入（严格对照 `paf8_core.sv:132-138`）**：
     - Ch0（启用时）：`delay64[0] = B + baseDelay[0]` → 低 32 位写入 `CONFIG` 偏移 `19` (`11 + 8`)，高 32 位写入偏移 `139`；
     - Ch7（启用时）：`delay64[7] = B + baseDelay[7]` → 低 32 位写入 `CONFIG` 偏移 `131` (`11 + 16*7 + 8`)，高 32 位写入偏移 `223` (`139 + 28*3`)；
     - Ch3..6（启用激光）：保持 `delay64[g] = baseDelay[g]`（从 `t = 0` 连续运行至任务结束，不重启）。
   - **无电机 DIR 空闲清零（落实 R1）**：
     - `CONFIG[1] (base_dir) = hasMotor ? (c.motor.clockwise ? 0x01 : 0x00) : 0x00;`（无电机时明确保持低电平 `0`）。
   - **有限模式（`N > 0`）截止与正式窗口激光完整性校验（落实 R3）**：
     - `G = 1ULL + (uint64_t(N) - 1ULL) / uint64_t(P)`；
     - 宽整数溢检：`B <= uint64_t(INT64_MAX)` 且 `G <= (uint64_t(INT64_MAX) - B) / uint64_t(baseCycleTicks)`；
     - `sequenceEnd = B + G * uint64_t(baseCycleTicks)`；
     - Ch0（启用时）：`count[0] = N`，`scanDuration = (G - 1ULL) * motorCycleTicks + ((N - 1ULL) % P) * stepPeriod + width[0]`；
     - Ch7（启用时）：`tail = delay64[7] + width[7]`，若 `tail > sequenceEnd` 拒绝（严禁下发 0），`count[7] = 1 + (sequenceEnd - tail) / period[7]`（验 `<= UINT32_MAX`）；
     - Ch3..6（启用激光）：
       1. 在 `[0, sequenceEnd]` 计算总脉冲数（同周期 Clock/Q 按 `max(tail)` 成对），若 `tail > sequenceEnd` 或超 `UINT32_MAX` 拒绝；
       2. **新增正式窗口完整性检查**：对每个选中的激光组，校验在正式扫描窗口 `[B, sequenceEnd]` 内至少能输出 1 个完整的 Clock 和 Q 脉冲（即末脉冲起点 `baseDelay + (count - 1) * period >= B` 且结束沿 `<= sequenceEnd`），不能仅靠预热期计数通过校验！
   - **连续模式（`N == 0`）**：
     - 所有启用通道 `count[g] = 0`；
     - `run_end = std::max<uint64_t>(B + baseCycleTicks, 1ULL)`（验 `<= INT64_MAX`）；
     - Ch0 启用时 `scanDuration = uint64_t(P - 1) * stepPeriod + width[0]`。
   - **`MOTION (0x25)` 报文**：
     - `hasMotor == true`：**62 字节**（`scan_axis = 0`, `return_axis = 255`, `scanDuration`, `run_end`, `group_size = P`, `group_gap = groupGap`）；
     - `hasMotor == false`：**54 字节**（`scan_axis = 255`, `return_axis = 255`, `scanDuration = 0`, `run_end`；严禁发 46/62/78 字节）。

### 3.3 `core/SerialTransport` 与 `core/FpgaController`
- **`SimulatedPaf8Firmware`**：
  - 可配置 `minorVersion`（`7` 或 `8`）；
  - 严格实现 R1（`v6.8` 无电机分支要求 `length == 54 && scan_axis == 255 && return_axis == 255 && (enable_mask & 7) == 0`，否则返 `0xAF`；`v6.7` 一律拒绝 `scan_axis == 255`）；
  - 独立解码 `CONFIG` 偏移 `19/139`（Ch0 64 位延迟）与 `131/223`（Ch7 64 位延迟），在虚拟时钟推进下精确模拟跨 `2^32` 延迟、预热中途 `STOP`（之后继续推进时钟超过原 `B` 与 `run_end`，绝无迟发 STEP/DAQ）及连续模式越过 `run_end` 后仍持续运行至 `STOP`。
- **`FpgaController`**：
  - 每次连接重新执行 `CAPS` 并刷新 `firmwareMinor_`（断开重连后绝不残留旧版本缓存！）；
  - `startRun()` 在发 `CONFIG` 之前执行版本门禁：若 `compiled.requiresV68() && firmwareMinor_ < 8`，直接阻断并报错：`当前固件为 PAF8 v6.7，无电机运行需要 PAF8 v6.8 固件（请将新版 BOOT.bin 拷入 SD 卡）`；
  - **预热期异常提前触发保护（落实复核 §3）**：在 `Running` 轮询期间，若 `warmupBoundaryTicks_ > 0` 且按主机单调时钟已过时长显著早于 `B`（例如 `elapsedSec + 0.5 < B_sec`），而固件回报的 `counts[0] > 0` 或 `counts[7] > 0` → **立即判定为“预热期时序异常：电机或 DAQ 提前触发”，记入错误日志并自动发起 `stopRun()` 急停保护，绝不静默显示为“正式运行中”！**

---

## 4. UI 界面与配置迁移（`ui/`）精确改动规格

### 4.1 左侧 `输出开关与预热` 卡片（精确 `objectName`）
- `checkMotor`（`电机开关（电机 1 · J3-17）`）
- `checkLaser`（`激光器开关`）+ 同行 `checkLaser1`（`Laser 1`）+ `checkLaser2`（`Laser 2`）
- `checkDaq`（`DAQ 开关（J3-21）`）
- `checkWarmup`（`激光器预热`）+ 同行 `editWarmupSeconds` + 后缀标签 `s`
- **交互细节**：
  - `checkLaser` 关闭时，`checkLaser1`、`checkLaser2`、`checkWarmup`、`editWarmupSeconds` 置灰（保留记忆，且灰显中的无效预热文本不阻断纯电机运行）；
  - `checkMotor` 关闭时，`btnDirection` 置灰，`editStepsPerCycle` / `editTotalSteps` 保持可编辑以控制全局周期 `G`；
  - `lblMotorSummary` 首行明确展示 **`实际输出：...`**（清晰点明有无电机/激光/DAQ）、全局周期 `G`、若启用预热显示 **`实际预热等待 B = X.XXX s（输入 W s，自首 Q 沿起算）+ 扫描 Y.YYY s = 总计 Z.ZZZ s`**（异频时显式附加“异步频率”标注，并注明定时到达不代表实测光强已稳）。

### 4.2 右侧 3 页签适配
- **`输出通道`（`ChannelTable`）**：删除 `checkLockToQ`；第 1 列改为只读状态 `已启用` / `已关闭`，严格镜像左侧开关；6 路启用行的频率/脉宽/延迟全部白字独立编辑，关闭行灰显保留数值。
- **`时序预览`（`TimingChart`）**：支持 64 位 `delay`；`B > 0` 时在 `t = B` 绘垂直虚线与标签 `预热结束 / 扫描开始 @ B`；关闭预热后立即恢复 `B = 0` 原时序不残留；无电机时 DIR 行灰显“未启用”。
- **`运行状态`（`RunStatusPage`）**：显示当前固件版本（`PAF8 v6.7` / `PAF8 v6.8`）；预热期显示 **`激光预热中（估算剩余 X.X s，依据实际等待 B）· 仅激光输出，电机与 DAQ 等待中`**（明确标明主机倒计时仅作估算）；预热期满切换为 `正式运行中`；若遇预热期提前计数保护则显示异常停机原因。

### 4.3 `ui/ConfigStore.cpp`（Schema v2 + R2 安全迁移规范）
- `schemaVersion: 2` 持久化 `switches`、`warmup`、`motor`、`channels`（无 `lockToQ`、无每通道 `enabled`）。
- **读取旧 `schemaVersion: 1` 文件的安全迁移规则（落实 R2）**：
  1. 遇到旧 `v1` 文件时，**先保留原文件副本**（同目录写 `config.v1.bak.json`，若已存在不覆写），绝不在用户确认前静默覆盖原 `v1` 文件；
  2. **激光组严格配对迁移（严禁静默补开 Q）**：
     - `(Ch3=0, Ch4=0) → laser1=false`；`(Ch3=1, Ch4=1) → laser1=true`（Laser 2 同理）；
     - **凡遇到 `(1, 0)` 或 `(0, 1)` 半开状态**：强制将该组置为关闭（`false`），设置 `migrationWarning` 与 `migrationRequiresConfirm = true`，明确列出受影响通道（如 `旧配置中 激光 1 仅启用了外触发而关闭了 Q，已安全关闭该组；请在确认是否整组启用并点击“离线检查”保存后再运行`），**在用户显式确认保存前阻止直接启动与自动覆写**！
  3. **旧版锁频差异显式迁移（严禁静默改频）**：
     - 若旧 `v1` 为 `lockToQ == true` 且存在启用 Q 频率 `maxQHz`，而手填 `motor1.frequencyHz` 或 `daqSync.frequencyHz` 与 `maxQHz` 不一致：保留原 `v1` 备份供查，将载入的电机/DAQ 频率按旧版实际运行频率 `maxQHz` 填充（不悄悄跌回旧手填值），并在日志与提示中清晰列出前后数值差异（例如 `旧版锁频已移除：电机 1 原手填 8 Hz，按旧实际运行频率 10 Hz 载入；DAQ 原手填 6 Hz → 10 Hz`）。

---

## 5. 完整验收矩阵（E01–E10 + A01–A09）与交付要求

### 5.1 必过验收矩阵（本机离线必须 100% 自动化通过 E01–E10 & A01–A08；A09 归入实机清单）

| 编号 | 场景与故障注入 | 必过断言 |
|---|---|---|
| **E01** | 锁频移除 | 无 `checkLockToQ`；6 路频率全白字独立编辑；改 Q 不改电机/DAQ |
| **E02 / A01** | 三开关 + Laser1/2 联动 & 默认防误发 | `Laser 1` 同步控 Ch3+Ch4，`Laser 2` 同步控 Ch5+Ch6；关总开关保留勾选记忆；开总激光无勾报错；三开关全关报错；单开电机（关激光+关 DAQ）得 `0x01`，单开激光 1（关电机+关 DAQ）得 `0x18`，全开得 `0x99`，摘要首行准确列出实际启用物理输出 |
| **E03 / E04 / A02** | `v6.7` ↔ `v6.8` 双版本切换与重连隔离 | `v6.7` 下有电机预热通过、无电机在 `CONFIG` 前拦截；切换至 `v6.8` 重连后无电机 54B `MOTION` 通过；再切回 `v6.7` 重连无旧版本缓存残留 |
| **A03** | R1 协议反例（RTL Testbench + 模拟器双端） | 注入 `enable_mask=0x19/0x1A/0x1C` 配 54B `MOTION(255,255)`、注入 `46B/62B/78B` 配 `(255,255)`、注入 `return_axis=1` 配 `scan_axis=255`，每例从新 `CONFIG` 开始均返 `0xAF`、后续 `START` 失败且零 STEP；对照合法 54B 有限完成、连续可停 |
| **E05** | 全局步数 `N` 与 `P` 控制无电机触发 | `motor=0, laser=1, daq=1` 时 `N=10, P=2` → `G=5`，DAQ 精确 5 次；`N=0` 全局连续直至急停 |
| **E06 / A04** | 预热黄金算例（首 Q 延迟为 0） | `Ch3/4 = 10 Hz, delay=0`, `Ch0/7 = 10 Hz, delay=100 μs`, `W=5 s`, `N=5, P=1`：`Tref=0`, **`B=250,000,000 ticks`**, 首 STEP/DAQ 在 `250,005,000`, `sequenceEnd=275,000,000`；Ch0/7 各 5 次，激光 55 对，边界不丢不重 |
| **A05** | 跨 32 位延迟边界（`W=100 s`） | 同 A04 改 `W=100 s`：`delay64 = 5,000,005,000`（**`delay_hi = 1`, `delay_lo = 705,037,704`**，位于 `CONFIG` 偏移 `139/19` 与 `223/131`）；有限与连续模式跨 `2^32` 均不提前触发，连续模式越过 `run_end` 后仍运行至 `STOP` |
| **E07 / A06** | R3 慢 Q 反例、双激光不同首延迟、非整周期 `W`、关闭预热与越界保护 | `1 Hz Q delay=0.5 s + W=0.1 s` 验证 `Tref=25,000,000`、`B >= 30,000,000` 覆盖最后启动的激光；双激光取最大首 Q；正式窗口 `[B, sequenceEnd]` 容不下完整激光组直接拒绝；异频显式标记 `asyncRates`；关闭预热后 `B=0` 无残留；非法 `W`（空/0/-1/3601）在预热生效时拒绝 |
| **A07** | 预热中途与 `B` 前一拍急停 + 提前计数异常保护 + 断线 | 预热中途及 `B-1 tick` 发 `STOP`，继续推进模拟时钟越过原 `B` 与截止点，断言零迟发 STEP/DAQ，再启新一轮重新计时；注入预热期提前出现非零 Ch0/Ch7 计数，断言控制器报错并自动 `STOP`；预热期串口断线进 `Uncertain` 绝不视为已停 |
| **E08** | 时序图预热虚线与状态页倒计时 | 离线截图亲测预热虚线（按 `B` 标注）、无电机 DIR 灰显、状态页预热估算倒计时及固件版本显示无裁切 |
| **E09 / A08** | `ConfigStore` v2 往返 & v1 安全迁移 & 灰显预热不阻断 | v1 单 Clock (`10`) 迁移为关闭且阻止未确认启动、不覆写原文件；v1 `lockToQ=true` 手填不同保留备份、按旧生效频率载入并记差异日志；无效预热秒数在关闭激光（灰显）后不阻断仅电机启动 |
| **E10** | `firmware_v6_8/` 静态核查、双环境回归与隔离性 | 逐项核对 `paf8_core.sv`、`tb_paf8_core.sv`、脚本 `paf8_v6_8.bit`、`zynq_fsbl.elf` SHA-256；`build.cmd -Test`（PS 5.1）与 `tools\build.ps1 -Test`（`pwsh` 7）均退出码 0；原 `T01–T10`（除已删锁频）全过；主工作树 `v1-baseline` 与 `Z:\scz\正点原子` 零改动 |
| **A09（待实机）** | 高低有效极性、硬件波形与采集端首帧对齐 | 列入回执“待实机验证”：高低有效各测一次，含 `CONFIG` 切极性检查、示波器/逻辑分析仪核对选中组 Clock/Q、STEP、DAQ_SYNC 与接收端首帧，确认预热期内零有效 STEP/DAQ 与本轮采集帧 |

### 5.2 分阶段实施与标准交付回执（`V2_3_EXECUTION_RECEIPT.md`）
按 **Stage 1（`firmware_v6_8/`）→ Stage 2（`core/` + `CoreTests` 过 A02–A07/E01–E07）→ Stage 3（`ui/` + `ConfigStore` + `UiSelfTest` + 双环境 `build.cmd -Test` / `pwsh` + 离线截图目视审查）→ Stage 4（隔离性复核 + 本地 commit 到 `refactor/minimal` + 交付 `V2_3_EXECUTION_RECEIPT.md`）** 执行。

回执必须严格分 5 栏如实填报（所有数字取自一手命令输出）：
1. 总体结论与 `refactor/minimal` 新增 commit SHA 列表；
2. 静态复核（上位机、`firmware_v6_8/` RTL/Testbench/脚本逐项对照、`paf8_core` 零 Qt 核实）；
3. 本机离线执行结果（PS 5.1 与 `pwsh` 7 实跑退出码与日志、E01–E10 & A01–A08 逐项表、离线截图逐张目视结果）；
4. 隔离性复核（主工作树 `v1-baseline`、旧 `PAimage_FPGA.exe`、旧 INI、`Z:\scz\正点原子`）；
5. **待办两类清单**：① 待 Vivado 机器执行（RTL 仿真、综合 `paf8_v6_8.bit`、生成并烧写 `BOOT.bin`）；② 待实机验证（含 A09 高低有效极性与采集端首帧对齐）。
