# 执行代理作业指导书：独立 FPGA 控制程序精简重构（v2.2 Execution Spec）

> **致执行代理（Execution Agent）**：本文档为完整、自包含的实施规格与验收门禁。所有需求边界（D1–D4）与复核修订（[MINIMAL_REFACTOR_REVIEW.md](./MINIMAL_REFACTOR_REVIEW.md)）均已最终确认。请严格按本文档的 **红线约束 → 分阶段里程碑 → 验收矩阵 → 交付回执** 执行，无需向用户重复询问已定事项；仅当遇到无法解决的外部环境阻塞时停止汇报。

---

## 0. 执行红线与环境清单（MUST / MUST NOT）

### 0.1 路径权限边界（严禁越界）

| 路径 | 权限 | 说明 |
|---|---|---|
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\fpga_control\` | **唯一可写代码目录** | 处于独立 `git worktree`（分支 `refactor/minimal`）。所有代码新增、修改、删除、构建与文档均限在此目录下 |
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\src\`、`\tests\` | **禁止修改** | 本次重构彻底解耦旧联合引擎，不再引用也不修改这两个目录 |
| `D:\Antigravity\PAEFPGAMODULE`（主工作树） | **严格冻结** | 分支 `v1-baseline`（tag `v1.14.25-baseline`, commit `bf63d8d`）。严禁修改任何文件；既有 `fpga_control\bin\PAimage_FPGA.exe`（1,360,351 bytes）必须原样保留 |
| `Z:\scz\正点原子\上位机`、`Z:\scz\正点原子\下位机\PAF8_v6.7_20261210`、`D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` | **严格只读** | 仅允许只读查阅 RTL/参考源码，禁止任何写入 |
| `C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini` | **严禁读写** | 旧版用户配置。新程序使用独立配置 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`；所有测试与截图必须通过 `--config <temp_path>` 重定向至 `%TEMP%` 沙箱 |

### 0.2 本机已核实构建工具链（无需搜索猜测）
- **Qt 6.8.0 MinGW Kit**：`D:\Qt\Qt6.8.0\6.8.0\mingw_64`（`Qt6_DIR = D:\Qt\Qt6.8.0\6.8.0\mingw_64\lib\cmake\Qt6`）
- **CMake**：`D:\Qt\Qt6.8.0\Tools\CMake_64\bin\cmake.exe`
- **Ninja**：`D:\Qt\Qt6.8.0\Tools\Ninja\ninja.exe`
- **MinGW g++**：`D:\Qt\Qt6.8.0\Tools\mingw1310_64\bin`
- **windeployqt**：`D:\Qt\Qt6.8.0\6.8.0\mingw_64\bin\windeployqt.exe`
- **路径与 PowerShell 注意事项**：
  - 工作树路径为纯 ASCII，MinGW/moc 直接构建无需 junction。
  - PowerShell 启动 WIN32 GUI 进程执行 `--test-ui` / `--screenshot` 时，**必须使用 `Start-Process -Wait -PassThru`**，不要用 `& exe`（会立即返回导致读不到未写完的日志/PNG）。

### 0.3 禁止反模式清单（违反任一条视为验收失败）
1. **禁止依赖旧工程**：`CMakeLists.txt` 严禁引用 `PAIMAGE_HOST_DIR`、上层 `src/fpga_control.cpp` 或上层 `tests/`。
2. **禁止 `paf8_core` 引入 Qt / 文件 I/O / JSON**：`core/` 纯 C++17 静态库仅允许标准库 + Win32 串口 API（`kernel32`）。配置文件 JSON 读写必须放至 `ui/ConfigStore`，使用 Qt 内置 `QJsonDocument` + `QSaveFile`，不要手写 JSON 解析器。
3. **禁止模拟固件复用编译器公式**：`SimulatedPaf8Firmware` 必须按 `paf8_core.sv` / `paf8_channel.sv` 规则独立校验报文与模拟通道计数，严禁调用 `Paf8Protocol::compile()` 的内部推导函数。
4. **禁止空白/非法文本静默转 0**：`电机 STEP 总数` 留空或含非法字符必须按字段报错，严禁当作 `0`（连续模式）放行。
5. **禁止有限启用通道下发 `count = 0`**：有限模式下若某启用通道在 `sequenceEnd` 前容不下首脉冲，必须离线拒绝，严禁下发 `0` 变成意外无限输出。
6. **禁止在 `Uncertain` 态允许切换端口**：严禁通过切到另一块空闲板卡来解除原目标板卡的“停止未确认”锁态。
7. **禁止混淆模拟与实机结果**：无开发板在线时，所有实机验证项必须标注 `待实机验证`，严禁声称已通过实机测试。

---

## 1. 已确认产品规格（D1–D4 固定输入）

- **D1（输出通道裁剪）**：UI 与实测计数表固定展示 **6 路**（物理槽位 `{0, 3, 4, 5, 6, 7}`）：
  `电机 1 (J3-17)`、`激光 1 外触发 (J3-9)`、`激光 1 Q (J3-11)`、`激光 2 外触发 (J3-13)`、`激光 2 Q (J3-15)`、`DAQ_SYNC (J3-21)`。物理槽 `1, 2`（电机 2/3）在 UI 隐藏，协议中 `enabled = 0, activeLow = 0`。
- **D2（频率设定）**：6 路均保存独立手填 `周期频率 Hz`；表头提供复选框 **`锁定电机 1 和 DAQ 周期频率至最高 Q`**（默认勾选）。勾选且存在已启用 Q 时，仅覆盖生效副本与只读蓝字显示；取消勾选或最后一路 Q 关闭时无损恢复手填值。
- **D3（运行终止与自动保存）**：
  - 有限模式（`totalSteps = N > 0`）：共用计划截止时间 `sequenceEnd = G × cycleTicks`，各启用通道仅输出能在截止前完整结束的脉冲；
  - 连续模式（`totalSteps = 0`）：所有启用通道 `count = 0`，持续输出直至手动“停止运行”；
  - 保存时机：`离线检查`（校验通过且零串口访问）与 `开始运行`（下发硬件前）均原子保存当前有效配置至 `config.json`；写盘失败保留“已修改”并阻止本次启动。
- **D4（手动方向电平约定）**：`DIR0 (J3-19)` 约定 **`高电平 (1) = 顺时针`**、**`低电平 (0) = 逆时针`**（物理旋向由用户实机核对）。
- **彻底移除项**：测试 10 步、独立“保存参数”按钮、独立“参数”分组框、冗余“急停 FPGA”按钮、运动轴角色、平移轴、旋转轴、所有机械标定、扫描任务与末步复位、同步与采集、DAQ 八路选通（含时序图开关选通模式下拉框）与外接报警 UI。
- **硬件范围说明**：删除外接报警 UI 不改变固件物理逻辑——`paf8_core.sv:168` 仍根据激光忙态驱动 `J3-29 (laser_active)`，`AUX mode=0` 仅禁用八路选通；Ch7 (`DAQ_SYNC`) 保留为独立脉冲输出，不控制采集卡。

---

## 2. `PAF8 v6.7` 二进制协议逐字节规范（直接对照 `paf8_core.sv`）

### 2.1 链路与帧格式
- 串口参数：`115200 8N1`，无硬件/软件流控，关闭 DTR/RTS 复位控制；单次读片超时 `20 ms`，事务总超时 `900 ms`。
- 通用帧格式（全小端序 Little-Endian）：
  `[0x55, cmd (u8), len (u8), payload[0..len-1], sum8 (u8)]`
  其中 `sum8 = (0x55 + cmd + len + Σ payload[i]) & 0xFF`。

### 2.2 全命令与应答字节偏移表

| 命令 | 主机发出 (`cmd`, `len`) | 固件应答 (`resp_cmd`, `len`) | 逐字节载荷布局（小端）与硬校验 |
|---|---|---|---|
| **CAPS** | `0x20`, `0 B` | `0xB8`, `14 B` | `[0..3]="PAF8"`, `[4]=6 (major)`, `[5]=7 (minor)`, `[6..9]=50000000 (u32)`, `[10]=1 (pinMap)`, `[11]=8 (pulses)`, `[12]=3 (dirs)`, `[13]=0xFF (flags)`。<br>**严格限定上述 14 字节完全匹配，否则拒绝连接** |
| **CONFIG** | `0x21`, `251 B` | `0xA0`, `1 B` (`[0]=0x21`) | `[0]=enable_mask`（bit 1,2 必须为 0；bit 0 必须为 1）；<br>`[1]=base_dir`（`clockwise ? 0x01 : 0x00`）；<br>`[2]=active_low`（bit 1,2 必须为 0）；<br>`[3..6]=run_id`（u32, `!= 0`）；<br>`[7..10]=dir_setup`（u32, `min(delay[0], 5000)`, 必 `>= 1`）；<br>`g=0..7` 基础块位于 `11 + 16*g`：`[+0..3]=period`, `[+4..7]=width`, `[+8..11]=delay_lo`, `[+12..15]=count`（禁用通道全 0；Ch0 `period` 填 `stepPeriodTicks`）；<br>`g ∈ {0,1,2,7}` 扩展块位于 `E = 139 + 28*(g==7 ? 3 : g)`：`[+0..3]=0 (delay_hi)`, `[+4..7]=1 (inner_count)`, `[+8..15]=0 (inner_gap u64)`, `[+16..19]=1 (outer_count)`, `[+20..27]=0 (outer_gap u64)` |
| **AUX** | `0x26`, `13 B` | `0xA0`, `1 B` (`[0]=0x26`) | `[0..3]=run_id`, `[4]=0 (mode disabled)`, `[5..8]=0`, `[9..12]=0` |
| **MOTION** | `0x25`, `62 B` | `0xA0`, `1 B` (`[0]=0x25`) | `[0..3]=run_id`, `[4]=255 (return_axis disabled)`, `[5..12]=0 (return_delay)`, `[13..16]=0 (return_count)`, `[17..20]=1 (return_repeats)`, `[21..28]=0 (return_gap)`, `[29..36]=0 (return_window)`, `[37]=0 (scan_axis=Motor1)`, `[38..45]=scan_duration (u64, !=0)`, `[46..53]=run_end (u64, !=0 && bit63==0)`, `[54..57]=group_size (u32, P >= 1)`, `[58..61]=group_gap (u32, >= 1)` |
| **START** | `0x22`, `4 B` | `0xA0`, `1 B` (`[0]=0x22`) | `[0..3]=run_id` |
| **STOP** | `0x23`, `0 B` | `0xA0`, `1 B` (`[0]=0x23`) | 无载荷。`paf8_core.sv:238` 无视回复忙立即执行；ACK 可能丢失，**必须再查 STATUS 确认空闲** |
| **STATUS** | `0x24`, `0 B` | `0xB9`, `39 B` | `[0]=state` (`0=IDLE, 1=ARMED, 2=RUNNING, 3=DONE, 4=FAULT`), `[1]=fault`, `[2]=quiescent (0/1)`, `[3..6]=run_id (u32)`, `[7+4*g .. 10+4*g]=counts[g]` (`g=0..7`, u32) |
| **REJECT** | — | `0xAF`, `2 B` | `[0]=rejected_cmd`, `[1]=reason_code`（任何 `0xAF` 立即判当前命令失败并在错误消息中附带 `cmd` 与 `reason`） |

### 2.3 编译器精确数学公式与边界校验（`core/Paf8Protocol.cpp`）

常量：`kClockHz = 50,000,000`，`kTicksPerUs = 50`（1 tick = 20 ns = 0.02 μs）。所有浮点数先查 `std::isfinite`。

1. **输入与锁频解析**：
   - Ch1/Ch2 强制清零。
   - 若 Ch4 启用而 Ch3 未启用 → 拒绝；若 Ch6 启用而 Ch5 未启用 → 拒绝。
   - 若 Ch0 未启用 → 拒绝（错误信息：`单电机模式需要启用电机 1`）。
   - `P = motor.stepsPerCycle`：要求 `P >= 1`。
   - `lockToQ == true` 时，求 `maxQHz = max({Ch4.enabled ? Ch4.frequencyHz : 0, Ch6.enabled ? Ch6.frequencyHz : 0})`；若 `maxQHz > 0`，生效副本中 `effFreq[0] = effFreq[7] = maxQHz`；若 `maxQHz == 0`，使用 Ch0/Ch7 手填频率。
2. **电机 1（Ch0）量化**：
   - `effFreq[0] > 0`；`cycleTicks = llround(50e6 / effFreq[0])`，要求 `2 <= cycleTicks <= UINT32_MAX`。
   - `stepPeriodTicks = cycleTicks / P`，要求 `stepPeriodTicks >= 2`。
   - `width[0] = llround(Ch0.widthUs * 50.0)`，要求 `1 <= width[0] < stepPeriodTicks`。
   - `delay[0] = llround(Ch0.delayUs * 50.0)`，要求 `Ch0.delayUs >= 0` 且 `1 <= delay[0] <= UINT32_MAX`（即 `>= 0.02 μs`；`< 0.02 μs` 报错：`电机 1 首脉冲延迟须 ≥ 0.02 μs（用于 DIR 建立时间），建议 ≥ 100 μs`）。
   - `dirSetupTicks = min<uint32_t>(delay[0], 5000u)`。
   - 防跨周期：`delay[0] + uint64_t(P - 1) * stepPeriodTicks + width[0] <= cycleTicks`（用宽整数防溢出）。
   - `groupGap = uint32_t(cycleTicks - uint64_t(P - 1) * stepPeriodTicks - width[0])`，要求 `groupGap >= 1`。
3. **其他启用通道（Ch3, 4, 5, 6, 7）量化**：
   - `effFreq[g] > 0`；`period[g] = llround(50e6 / effFreq[g])`，要求 `2 <= period[g] <= UINT32_MAX`。
   - `width[g] = llround(Ch[g].widthUs * 50.0)`，要求 `1 <= width[g] < period[g]`。
   - 延迟：对 `g ∈ {4, 6}`，`absDelayUs = Ch[g-1].delayUs + Ch[g].delayUs`；其余 `absDelayUs = Ch[g].delayUs`。要求 `absDelayUs >= 0`，`delay[g] = llround(absDelayUs * 50.0)` 且 `delay[g] <= UINT32_MAX`。
   - 单周期约束：`uint64_t(delay[g]) + width[g] <= period[g]`（若 Ch7 启用，此式天然保证同周期时精确触发 `G` 次）。
4. **有限模式（`N = motor.totalSteps > 0`）**：
   - 周期数：`uint64_t G = 1ULL + (uint64_t(N) - 1ULL) / uint64_t(P)`。
   - 宽整数溢出检查：`if (G > uint64_t(INT64_MAX) / uint64_t(cycleTicks))` → 拒绝（`计划运行时长超出 64 位非负时钟范围`）。
   - `sequenceEnd = G * uint64_t(cycleTicks)`（必 `1 <= sequenceEnd <= INT64_MAX`）。
   - `uint64_t lastInGroup = (uint64_t(N) - 1ULL) % uint64_t(P) + 1ULL`。
   - `scanDuration = (G - 1ULL) * uint64_t(cycleTicks) + (lastInGroup - 1ULL) * uint64_t(stepPeriodTicks) + uint64_t(width[0])`（必 `>= 1` 且 `<= sequenceEnd`）。
   - `count[0] = N`。
   - 对每个启用的 `g ∈ {3, 4, 5, 6, 7}`：
     - 默认 `tail = uint64_t(delay[g]) + width[g]`；
     - 若 `g ∈ {3, 4, 5, 6}` 且同组 `ext = (g==4||g==6 ? g-1 : g)` 与 `ext+1` 均启用且 `period[ext] == period[ext+1]`，则 `tail = max(uint64_t(delay[ext])+width[ext], uint64_t(delay[ext+1])+width[ext+1])`（保证同周期 Clock/Q 末次成对）；
     - 若 `tail > sequenceEnd` → **直接拒绝**（`通道首脉冲超出本轮截止时间，无法输出完整脉冲`），**严禁下发 0**；
     - `uint64_t cnt = 1ULL + (sequenceEnd - tail) / uint64_t(period[g])`；若 `cnt > UINT32_MAX` → 拒绝；否则 `count[g] = uint32_t(cnt)`。
   - `MOTION` 填入 `scanDuration`、`run_end = sequenceEnd`、`group_size = P`、`group_gap = groupGap`。
5. **连续模式（`N == 0`）**：
   - 所有启用通道 `count[g] = 0`。
   - `scanDuration = uint64_t(P - 1) * stepPeriodTicks + width[0]`（必 `>= 1`）。
   - `run_end = cycleTicks`（满足 `paf8_core.sv:187` 非零校验；因启用通道 `channel_busy` 恒 1，永不自动 `DONE`）。
   - `group_size = P`、`group_gap = groupGap`。

---

## 3. 完整 7 态状态机与线程并发规格（`core/FpgaController`）

### 3.1 状态枚举与并发防竞态设计
```cpp
enum class ControllerState {
    Disconnected,   // 未连接
    Connecting,     // 后台异步握手中
    ConnectedIdle,  // 已验证 v6.7 空闲（低频 2000 ms 拔线探测）
    Starting,       // 正在执行 CONFIG -> AUX -> MOTION -> STATUS -> START
    Running,        // 运行中（后台 1000 ms STATUS 轮询；含握手接管态）
    Stopping,       // 正在执行抢占式 STOP + 独立 STATUS 确认
    Uncertain       // 停止未确认（锁定原目标端口与 runId，拦截关窗）
};
```
- **串行化与代次**：
  - 维护单工作线程（或严格互斥的串口事务队列）+ `uint64_t connectionGen_` + `uint64_t opGen_` + `std::atomic<bool> cancelBackground_`（**仅用于打断后台轮询/拔线探测/未发 START 的配置步骤，绝不取消 STOP 及其后的 STATUS 确认**）。
  - 所有异步回调携带发起时的 `(connectionGen, opGen)`；若与当前代次不匹配，静默丢弃。
- **关键状态迁移硬规则**：
  1. **连接握手 (`connectAsync(port)`)**：
     - 仅在 `Disconnected` 允许发起；进入 `Connecting` 后后台执行 `open(port)` → `CAPS (0x20)` 严格校验 v6.7 → 初次 `STATUS (0x24)`。
     - 任一步失败或被取消 → 关闭句柄、回 `Disconnected`，日志写明 `port` 与失败阶段（打开串口 / CAPS 握手 / 版本不匹配 / 初始状态读取）。
     - 若初始 `STATUS` 为 `RUNNING (2)`、`FAULT (4)` 或 `!quiescent` → **禁止进入 `ConnectedIdle`**：若 `RUNNING` 则记入板端 `runId` 转入 `Running`（接管态）并告警；若 `FAULT` 或异常非空闲则转 `Uncertain` 要求先点击“停止运行”。
     - 若初始 `STATUS` 为 `ARMED (1)` → 自动补发一次 `STOP (0x23)` + `STATUS` 清回 `IDLE (0)`，成功则进 `ConnectedIdle`，否则转 `Uncertain`。
  2. **空闲拔线探测 (`ConnectedIdle`)**：
     - 每 `2000 ms` 发起一次可抢占的 `STATUS (0x24)`；若通信失败或拔线，释放串口句柄、退回 `Disconnected`、日志报断线（`RunStatusPage` 标记已有计数为过期历史）。
  3. **受控启动 (`startRun(compiled, runId)`)**：
     - 仅在 `ConnectedIdle` 允许；先置 `Starting`，清空上轮实测计数；
     - 流程：`STATUS 预检(IDLE/DONE && quiescent && fault==0)` → `CONFIG (251B)` → `AUX (13B, mode=0)` → `MOTION (62B)` → `STATUS 自检(ARMED && quiescent && fault==0 && runId==nextId)`；
     - 若上述任意步骤前收到 `stopRun` 抢占，**立即中止且绝不发 `START`**，直接转 `Stopping` 发 `STOP` 清理 `ARMED`；
     - 在向串口写出 `START (0x22)` **之前** 置 `startAttempted_ = true`：
       - `START` ACK 成功 → 记录 `startSentAt`、`startAckAt`，进入 `Running`；
       - `START` 丢 ACK / 超时 → **绝不重发 `START`**，立即转 `Stopping` 执行停止确认。
  4. **运行轮询 (`Running`)**：
     - 每 `1000 ms` 查一次 `STATUS (0x24)`；仅当帧合法（39B）且 `runId == activeRunId_` 时发布实测计数快照（`counts[0..7]`）。
     - `state == DONE (3) && quiescent == 1 && fault == 0`（包括首个 `STATUS` 即已完成）→ 正常结束，保留末帧计数，转 `ConnectedIdle`。
     - 计数达 `0xFFFFFFFF` → 正常保持 `Running`，UI 附注“已达计数上限”。
     - `runId` 突变、`fault != 0`、`state == FAULT (4)`、意外 `IDLE (0)`/`ARMED (1)` 或读超时 → 绝不报正常完成，记错误日志并自动转 `Stopping`。
  5. **统一抢占停止 (`stopRun(StopIntent)`)**：
     - `StopIntent` 分 4 种：`KeepConnected`（普通点“停止运行”）、`DisconnectAfter`（运行中点绿色“已连接”）、`CloseAppAfter`（运行中点关窗）、`DirectUnconnected`（未连接时点“停止运行”）。
     - 立即置位 `cancelBackground_` 中断在途轮询/配置；合并重复停止请求；
     - **`DirectUnconnected` 分支**：不校验表单、不保存、不发 `CAPS`，临时打开当前串口输入框端口执行最多 2 轮 `STOP + STATUS`；若从未启动过且打不开端口，日志记录“无法打开串口 `<port>`，未发送 STOP”，保持 `Disconnected` 不锁死；若打开发送并确认 `IDLE && quiescent && fault==0`，释放临时句柄并保持 `Disconnected`；若打开后发了 STOP 却无法确认空闲，转 `Uncertain` 锁定该端口。
     - **已连接/运行/启动/未确认分支**：最多 2 轮发送 `STOP (0x23)`（丢 ACK 照常查状态）+ 独立 `STATUS (0x24)`；要求 `state == IDLE (0) && quiescent == 1 && fault == 0`（若为 `ARMED (1)` 视为未解除，继续重试 `STOP`）。确认成功后按 `StopIntent` 回到 `ConnectedIdle` / 断开回 `Disconnected` / 放行关窗；2 轮仍失败则释放句柄进入 `Uncertain`，锁定 `targetPort_` 与 `activeRunId_`。
  6. **未确认态 (`Uncertain`) 与跨板防护**：
     - 锁定 `portEdit` 不可编辑，仅允许点击“停止运行”针对原 `targetPort_` 重试；窗口 `closeEvent` 拦截并弹窗。
     - **仅当**需要从永久消失的 USB 端口脱困时，在状态/弹窗提供独立的显式二次确认重置（要求用户确认物理设备已断电或停止）并写入高危告警日志，绝不通过改串口框静默解除。

---

## 4. UI 规范、控件 `objectName` 约定与数据结构

### 4.1 必选 `objectName` 与动态属性约定（供 `UiSelfTest` 与截图稳定寻址）
- 主窗口：`mainWindow`，默认 `1440×860`，最小 `1060×660`，标题 `FPGA Control 2.0 · 单电机极简版`。
- 左侧控制栏（定宽 `380 px`，顶部 `连接` + `运行` 固定永不滚动；中部 `单电机` 卡片在小窗口/高 DPI 下自动可滚动，保障红色 `停止运行` 始终可见）：
  - `portEdit` (`QLineEdit`)
  - `btnConnect` (`QPushButton`，动态属性 `connState` 严格仅取 `"disconnected"` [蓝 `#0078D4` / `未连接`]、`"connecting"` [灰 `#5A5A5A` / `连接中`]、`"connected"` [绿 `#107C10` / `已连接`])
  - `btnStart` (`QPushButton`, `kind="run"`, `开始运行`)
  - `btnStop` (`QPushButton`, `kind="stop"`, `停止运行`)
  - `btnOfflineCheck` (`QPushButton`, `kind="secondary"`, `离线检查`)
  - `lblRunAlert` (`QLabel`，仅在 `Uncertain` / 接管故障时显示红色醒目提示 `停止未确认：请恢复原串口并点击停止运行`)
  - `lblParamState` (`QLabel`，提示已保存/已修改/已锁定)
  - `editStepsPerCycle` (`QLineEdit`，标签 `每周期 STEP 数`)
  - `editTotalSteps` (`QLineEdit`，标签 `电机 STEP 总数（0 = 连续）`)
  - `btnDirection` (`QPushButton`, `kind="flat"`，文案 `顺时针 · DIR 高 (J3-19)` / `逆时针 · DIR 低 (J3-19)`)
  - `lblMotorSummary` (`QLabel`, `role="value"`，显示总 STEP、周期数 `G`、末组 STEP 数、组内 STEP 频率、预计周期截止时长；连续模式明确标注 `连续无限运行（手动停止）`)
  - `lblFormError` (`QLabel`, `role="error"`)
  - `logView` (`QPlainTextEdit`，只读，最多 500 条，带 `HH:mm:ss` 时间戳)
- 右侧 3 页签（`displayTabs`）：
  - 页签 0 `输出通道`：`checkLockToQ` (`QCheckBox`, `锁定电机 1 和 DAQ 周期频率至最高 Q`)、`channelTable` (`QTableWidget`, 6 行 × 6 列，物理槽位 `{0, 3, 4, 5, 6, 7}`)。
  - 页签 1 `时序预览`：`timingChart`（7 行：Ch0 STEP、Ch0 DIR、Ch3、Ch4、Ch5、Ch6、Ch7；**修复副标题高度为 `rowH / 2`**）、导航按钮 `btnOverview` / `btnDetail` / `btnZoomIn` / `btnZoomOut` / `btnPanLeft` / `btnPanRight`、`rangeStart` (`110 px`)、`rangeSpan` (**`130 px`，修复科学计数法左裁切**)、`btnApplyRange`。无显示模式下拉框。
  - 页签 2 `运行状态`：`statusTable`（6 行，物理槽 `{0, 3, 4, 5, 6, 7}`）、6 项遥测标签、`lblStatusFreshness`（实时回报 vs 断线已过期历史）、`statusDetails`（原始报文详情）。
- 底部摘要框 `statusBox` + 3 格状态栏 `linkState` / `fpgaState` / `parameterState`。

### 4.2 单元格未失焦提交与 `ConfigStore` JSON Schema
- 每次点击 `离线检查` 或 `开始运行` 时，先调用 `ChannelTable::commitPendingEdit()`（触发当前编辑控件提交并清除焦点），再统一读取全部字段构造快照。
- `ui/ConfigStore` 使用 `QJsonDocument` + `QSaveFile` 原子读写 `config.json`（`schemaVersion: 1`，仅保存手填频率与 `lockToQ`）。默认配置统一来源于 `paf8::ControlConfig::makeDefault()`：
  - `port="COM3"`, `lockToQ=true`, `motor={stepsPerCycle:1, totalSteps:1000, clockwise:true}`
  - `motor1={enabled:true, activeLow:false, frequencyHz:10, widthUs:10, delayUs:100}`
  - `laser1Clk={enabled:true, activeLow:false, frequencyHz:10, widthUs:50, delayUs:0}`
  - `laser1Q={enabled:true, activeLow:false, frequencyHz:10, widthUs:20, delayUs:100}`
  - `laser2Clk={enabled:false, activeLow:false, frequencyHz:10, widthUs:50, delayUs:0}`
  - `laser2Q={enabled:false, activeLow:false, frequencyHz:10, widthUs:20, delayUs:100}`
  - `daqSync={enabled:true, activeLow:false, frequencyHz:10, widthUs:20, delayUs:100}`

### 4.3 三电机参考归档（`core/MultiAxisReference.h`）
- 仅包含 `#if 0 ... #endif` 注释参考块，显式注明来源 `v1-baseline (bf63d8d)` 的 `src/fpga_control.h`、`src/fpga_motion.h`、`src/fpga_sync.inl`、`src/fpga_final_return.inl`，简明留存 3 轴角色映射、3 轴分组、`inner/outer` 扫描嵌套与末步复位结构。

---

## 5. 逐文件实施蓝图与清理清单

全部位于 `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\fpga_control\`：

1. **新建 / 重写**：
   - `CMakeLists.txt`（产出 `paf8_core` 静态库、`paf8_core_tests`、`PAimage_FPGA_Minimal`）
   - `core/FpgaConfig.h`, `core/FpgaConfig.cpp`
   - `core/MultiAxisReference.h`
   - `core/Paf8Protocol.h`, `core/Paf8Protocol.cpp`
   - `core/SerialTransport.h`, `core/SerialTransport.cpp`（含 `Win32SerialTransport` 与独立 `SimulatedPaf8Firmware`）
   - `core/FpgaController.h`, `core/FpgaController.cpp`
   - `ui/AppInfo.h`, `ui/ConfigStore.h`, `ui/ConfigStore.cpp`, `ui/QtBridge.h`, `ui/QtBridge.cpp`
   - `ui/MotorParamPanel.h`, `ui/MotorParamPanel.cpp`
   - `ui/ChannelTable.h`, `ui/ChannelTable.cpp`
   - `ui/TimingChart.h`, `ui/TimingChart.cpp`
   - `ui/RunStatusPage.h`, `ui/RunStatusPage.cpp`
   - `ui/MainWindow.h`, `ui/MainWindow.cpp`, `ui/main.cpp`
   - `tests/CoreTests.cpp`, `tests/UiSelfTest.h`, `tests/UiSelfTest.cpp`
   - `resources/styles.qss`（增加 `QPushButton#btnConnect[connState=...]` 三态与 `lblRunAlert` 警示样式）
   - `resources/app.rc`（同步版本号 `2,0,0,0` 与描述 `PAimage FPGA Control Minimal`）
   - `tools/build.ps1`, `build.cmd`（部署至 `bin/PAimage_FPGA_Minimal.exe`；`-Test` 依次执行 `paf8_core_tests.exe` 和 `PAimage_FPGA_Minimal.exe --test-ui`）
2. **仅在新工作树中清理废弃文件**（`git rm`）：
   - `fpga_control/src/` 下所有旧 v1 源文件（已被 `core/` + `ui/` + `tests/` 完全替代）。主工作树 `v1-baseline` 中的原文件保持完整不变。

---

## 6. 分阶段里程碑与硬门禁（必须按序推进）

### Stage 1：纯 C++ 核心库 + 独立模拟固件 + 核心单测
- 实现 `core/*` 与 `tests/CoreTests.cpp`，编写独立 `CMakeLists.txt` 先编通 `paf8_core` 与 `paf8_core_tests`。
- **必须覆盖 T04 人工推导黄金向量**：
  - 输入：`P=4, N=5, cycle=100 ticks (500 kHz), Ch0 delay=2 (0.04 μs), width=3 (0.06 μs), clockwise=true; Ch7 delay=10, width=5, period=100; 其余禁用`。
  - 断言：`CONFIG` 251B、`AUX` 13B、`MOTION` 62B 逐字节匹配；`stepPeriod=25, group_size=4, group_gap=22, run_end=200, scanDuration=103`；波形采样与独立模拟固件得出 Ch0 上升沿严格在 `2, 27, 52, 77, 102`（共 5 步）、Ch7 上升沿在 `10, 110`（共 2 次），`STATUS` 回报 `counts[0]=5, counts[7]=2`。
- **门禁 G1**：`paf8_core_tests.exe` 在零编译警告（`-Wall -Wextra`）下退出码 `0`，覆盖 T01、T03–T09 核心协议与全部故障注入。

### Stage 2：Qt 6 界面、配置持久化与 UI 自动化自测
- 实现 `ui/*`、`resources/styles.qss`、`resources/app.rc`、`tests/UiSelfTest.*`、`tools/build.ps1`。
- 支持命令行参数：
  - 无参：正常启动（读写 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`）
  - `--test-ui [--log <path>]`：在临时沙箱内以模拟固件执行全套 UI 自测（T01–T10 界面路径）
  - `--screenshot <prefix> [--config <path>]`：离线渲染多状态窗口 PNG（`disconnected`, `connecting`, `connected_channels`, `timing_overview`, `timing_detail`, `timing_continuous`, `status_running`, `status_done`, `uncertain_alert`, `compact_1060x660`）
  - `--config <path>`：重定向配置文件路径
- **门禁 G2**：运行 `build.cmd -Test` 退出码 `0`，产出 `bin\PAimage_FPGA_Minimal.exe`、`paf8_core_tests.exe` 全部 PASS、`--test-ui` 全部 PASS。

### Stage 3：视觉截图审查、真窗口烟雾测试与隔离性复核
- 用 `Start-Process -Wait` 在 `%TEMP%\paimage_fpga_v2_shots` 生成全部离线截图，并用 `read_file` **逐张视觉核查**（确认三态蓝/灰/绿颜色清晰、左栏无截断且停止按钮在 `1060×660` 仍完全可见、`TimingChart` 副标题不裁切、`窗口 μs` 科学计数法不截断、无旧功能入口）。
- 启动真实窗口进程验证：正常显示 → 未连接直接关闭应立即退出（无弹窗拦截、退出码 0），且旧 `fpga_axes_v7.ini` 字节数与哈希完全不变。
- 隔离性复核：
  - `git -C D:\Antigravity\PAEFPGAMODULE status --short` 必须为空；
  - `D:\Antigravity\PAEFPGAMODULE\fpga_control\bin\PAimage_FPGA.exe` 存在且大小仍为 `1,360,351` bytes；
  - 在 `worktrees\minimal-refactor` 内 `git status` 只包含 `fpga_control/` 下的变更（不触碰 `src/`、`tests/`）。
- **门禁 G3**：上述全部核查无异常，将已完成改动在 `refactor/minimal` 分支按阶段干净提交（只本地 commit，不 push）。

### Stage 4：交付回执（`EXECUTION_RECEIPT.md`）
在 `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\fpga_control\EXECUTION_RECEIPT.md` 生成标准回执，**必须包含以下 5 个章节**（所有数字与输出必须取自真实运行结果）：
1. **总体结论**：PASS / BLOCKED 及简明摘要，列出 `refactor/minimal` 的 commit SHA 列表。
2. **静态复核**：文件改动统计、编译警告计数、与 v2.2 规格的逐项对照表（标明 `Core` 零 Qt 依赖核实结果）。
3. **离线执行结果（T01–T10 逐项表）**：附 `build.cmd -Test`、`paf8_core_tests.exe`、`--test-ui` 的真实命令行输出摘要、退出码、以及逐张离线截图的视觉检查结论与文件路径。
4. **隔离性复核**：主工作树 `v1-baseline` `git status`、旧版 `PAimage_FPGA.exe` 大小、旧 `fpga_axes_v7.ini` 未变动证明、`Z:\scz\正点原子` 未触碰声明。
5. **实机待测项清单（均标注 `待实机验证`）**：供用户上机复测 `COM` 真连断、拔线检测、示波器核对 `J3-17` STEP / `J3-19` DIR 与实际观察面旋向、`J3-21` Ch7 计数、有限/连续模式急停后各路空闲电平、`J3-29` 外接报警实际行为，以及与 `PAimageReceiverDiagnostics.exe` 联调零丢包复核。

---

## 7. 完整验收矩阵速查（T01–T10）

| 编号 | 覆盖场景与故障注入 | 必过断言 |
|---|---|---|
| **T01** | 慢握手、端口占用、非 v6.7 固件、握手中关窗、正常连断、空闲拔线 | 灰态禁重入；失败释放句柄回蓝并记端口与阶段；成功变绿；取消不被迟到回调改回绿；拔线撤销绿态 |
| **T02** | 空配置首次启动、表格单元格未失焦点击离线检查、改值再点开始、非法文本、只读配置目录 | 离线检查零串口访问且原子落盘；重启可恢复；抓包验证 `CONFIG` 为第二次未失焦值；非法输入精确报字段且不覆写；写盘失败阻止启动 |
| **T03** | 双 Q 为 100/200 Hz，依次关 200 Hz、关 100 Hz，再重勾与取消锁频 | 电机 1/DAQ 依次跟随 200 → 100 → 原手填值，Clock 不变；保存重载不丢手填值 |
| **T04** | `P=4, N=5, cycle=100, delay=2, width=3`，DAQ 同周期 (`delay=10, width=5`) | STEP 上升沿 `2, 27, 52, 77, 102`，`group_gap=22`，DAQ 2 次，`run_end=200`；预览、字节载荷与独立模拟固件计数全一致 |
| **T05** | `N=0` 连续运行 >3 周期后急停再启有限任务；注入 `0xFFFFFFFF` 计数饱和 | 不提前 `DONE`；停止确认后保持绿态可再启；饱和显示“已达计数上限”且仍运行 |
| **T06** | 配置中点停、`START` 丢 ACK、轮询阻塞中点停、`STOP` 丢 ACK、运行中点绿色按钮断开 | 取消后无迟发/重复 `START`；STOP 抢占不等 900 ms（记录请求到首字节写出耗时）；独立 `STATUS` 确认 `IDLE`；绿按钮先停再断 |
| **T07** | 握手时板卡已运行/故障、失联关窗、`Uncertain` 锁原口、原板恢复解除、新进程未连接直接急停 | 禁止误启与换板误解除；`Uncertain` 拦退出；原板确认后放行；未连接临时开口停机后释放句柄回蓝 |
| **T08** | 8 路不同实测计数、错 `runId`、短帧、`FAULT`、迟到回调、断线过期 | 仅显物理槽 `{0,3,4,5,6,7}`；异常帧不覆写且不误报完成；断线标明已过期 |
| **T09** | 空白输入、`0.019 μs` 延迟、`0.02 μs` 边界、负 Q 叠加越界、首脉冲跨截止、`run_end` 溢 `INT64_MAX` | 越界精确按字段拒绝，空白不转 0；`0.02 μs` 与尾沿恰好等于截止边界通过 |
| **T10** | `1060×660` 最小窗口及常规窗口截图检查三页、日志、按钮、旧入口与隔离性 | 停止按钮始终可见，时序文字与 `窗口 μs` 无裁切，无旧功能残留；主工作树与旧 INI 零变更 |
