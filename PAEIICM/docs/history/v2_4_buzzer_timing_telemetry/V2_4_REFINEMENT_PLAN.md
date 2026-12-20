# 执行代理作业指导书：v2.4 蜂鸣器策略、时序图交互优化与停机计数同步修复（v2.4.1 复核修订版）

> **致执行代理（Execution Agent）**：本文档已完整整合 [V2_4_REFINEMENT_REVIEW.md](./V2_4_REFINEMENT_REVIEW.md) 的全部复核修订（含两项阻断项修补）。起始基线为当前分支最新 HEAD **`refactor/minimal@37c34f1`**（已包含 `a9c9714` 16 mA 升级、`790712d` 与 `37c34f1` 离线向量编译器与完整 Vivado 回归工作流，**必须完整保留这些已有改动**）。请严格按 **红线约束 → 先补反例测试再修改实现 → 验收矩阵（F01–F08 + 全套回归）→ 交付回执** 执行。

---

## 0. 执行基线、红线与工具链边界（MUST / MUST NOT）

### 0.1 路径权限边界

| 路径 | 权限 | 说明 |
|---|---|---|
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\fpga_control\` | **唯一可写目录** | 分支 `refactor/minimal`（起点 **`37c34f1`**）。保留 `790712d` / `37c34f1` 已引入的便携离线互操作工具与 `firmware_v6_8/scripts/run_checks.ps1` 完整回归机制 |
| `D:\Antigravity\PAEFPGAMODULE\worktrees\minimal-refactor\src\`、`\tests\`、`fpga_control\src\` | **禁止修改 / 删除** | 保持上层旧目录与旧留存 `fpga_control\src\` 原样不动 |
| `D:\Antigravity\PAEFPGAMODULE`（主工作树） | **严格冻结** | 分支 `v1-baseline`（`bf63d8d`）。严禁修改任何文件；旧版 `fpga_control\bin\PAimage_FPGA.exe`（`1,360,351` bytes）必须完好 |
| `Z:\scz\正点原子\上位机`、`Z:\scz\正点原子\下位机\PAF8_v6.7_20261210`、`D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` | **严格只读** | 严禁任何写入 |
| `C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini` | **严禁读写** | 所有测试与截图必须通过 `--config <temp_path>` 重定向至 `%TEMP%` 沙箱 |

### 0.2 工具链与诚实边界
- **上位机工具链**：Qt 6.8.0 MinGW（`D:\Qt\Qt6.8.0\6.8.0\mingw_64`）、CMake、Ninja、MinGW g++；保持 `-Wall -Wextra -Werror` 零警告；PowerShell 启动 GUI 进程必须使用 `Start-Process -Wait -PassThru`；必须同时通过 `cmd /c build.cmd -Test`（PS 5.1）与 `pwsh -NoProfile -File .\tools\build.ps1 -Test`（PS 7）。
- **下位机工具链**：本机未安装 Vivado / `bootgen` / `iverilog`。执行代理在本机完成 `firmware_v6_8/` 的 RTL、Testbench、离线互操作脚本与静态校验更新，并在回执中**严格分列静态检查、本机离线测试、待 Vivado RTL 仿真/综合/烧卡、待实机联调**；**严禁编造仿真、综合或实机结果**。
- **架构红线**：`paf8_core` 继续保持零 Qt / 零文件 I/O / 零手写 JSON（F04 配置持久化测试放至 Qt 测试层，不污染 `CoreTests`）；保留 `DRIVE 16` XDC 与 `v6.8` 无电机硬校验。

---

## 1. 事项一：蜂鸣器“仅故障/急停报警”开关 + 鸣响改短至 30 ms

### 1.1 事件归属口径明确定义（不模糊、不误导）
- 沿用现役 `paf8_core.sv:282-291, 344` 的板端事件码体系，**明确写入口径与验收表**：
  - **报警事件（勾选“仅故障/急停报警”时仍发声）**：
    - `STOPPED (4)`：板卡在 `RUNNING` 态收到 `STOP (0x23)`（包含用户点击“停止运行”、运行中点击断开/关窗、以及上位机保护性急停）；
    - `ERROR (5)`：板卡进入 `FAULT` 故障态，或收到非法命令帧返回 `0xAF` 拒绝。
  - **普通提示事件（勾选“仅故障/急停报警”时完全静默）**：
    - `READY (1)`（配置就绪）、`STARTED (2)`（启动确认）、`FINISHED (3)`（自然完成 `DONE`）、`LASER (6)`（激光运行期间每 2 秒自动提醒）。
- **安全边界**：本开关仅控制板载蜂鸣器事件过滤，**绝不降低或延迟 `STOP (0x23)` 的立即停机优先级（绝不等 `0x27` ACK 才发 `STOP`），也不等同于新增外部物理急停检测传感器**。

### 1.2 下位机 `firmware_v6_8/` 精确改动（修补同拍漏响与在播残留阻断项）

#### (1) `rtl/paf8_buzzer.sv`
- 新增输入端口：`input wire alert_only`（`0` = 正常全事件模式；`1` = 仅 `STOPPED(4)` / `ERROR(5)` 报警模式）。
- **蜂鸣时长统一改短至 30 ms**：
  - `localparam integer SHORT_TICKS = 30 * TICKS_PER_MS;`
  - `localparam integer LONG_TICKS  = 30 * TICKS_PER_MS;`
  - 保留原有各事件鸣响次数（`STARTED` 1 声、`READY`/`STOPPED` 2 声、`FINISHED`/`ERROR` 3 声、`LASER` 每 2 秒 1 声）、声间隔（`GAP_TICKS`、`SEPARATE_TICKS`）和提醒周期（`REMINDER_TICKS`）；不改动声型（因统一为 30 ms，`READY` 与 `STOPPED` 同为 2 声、`FINISHED` 与 `ERROR` 同为 3 声，不作“次数区分全部事件”的承诺）。
- **组合层先过滤 + 立即取消在播普通声音（核心防漏响修补）**：
  1. 定义普通事件与报警事件判定：`wire is_alert_code = (event_code == STOPPED || event_code == ERROR);`，`wire is_normal_active = (active_event == READY || active_event == STARTED || active_event == FINISHED || active_event == LASER);`。
  2. **在计算 `chosen` 之前**，对旧 `pending` 和当拍输入统一按 `alert_only` 过滤（保留事件码 `1..5` 合法范围检查）：
     ```verilog
     always @* begin
         requests = alert_only ? (pending & 5'b11000) : pending;
         if (event_code >= READY && event_code <= ERROR && (!alert_only || is_alert_code))
             requests[event_code - 1'b1] = 1'b1;
         chosen = 0;
         if (requests[4])      chosen = ERROR;
         else if (requests[3]) chosen = STOPPED;
         else if (requests[0]) chosen = READY;
         else if (requests[1]) chosen = STARTED;
         else if (requests[2]) chosen = FINISHED;
     end
     ```
     后续时序逻辑所有写回均基于已过滤的 `requests`，杜绝旧 `READY` 在同拍被选中！
  3. **激光提醒计时器**：`if (!rst_n || !laser_active || alert_only)` 时直接清零 `laser_ticks <= 0; laser_due <= 0;`，确保取消勾选回正常模式后**绝不补播历史到期提醒**。
  4. **时序抢占优先级**：
     - **第一优先级（保持最高）**：`ERROR` 抢占与 `STOPPED` 抢占分支（即使在切 `alert_only = 1` 的同一拍恰好来了 `ERROR` 或 `STOPPED`，依然优先进入报警发声，不被取消分支吞掉！）；
     - **第二优先级**：`else if ((active_event == LASER && !laser_active) || (alert_only && is_normal_active))` → **立即终止在播普通声音与剩余声数**（`beep <= 0; phase <= IDLE; active_event <= 0; remaining <= 0; ticks <= 0;`，无论当前处于 `SOUND`、`GAP` 还是 `SEPARATE`）；
     - 激光提醒触发分支增加 `&& !alert_only`。

#### (2) `rtl/paf8_core.sv` 与 `rtl/paf8_top.sv`（新增 1 字节命令 `0x27`）
- 新增输出端口：`output reg buzzer_alert_only`（连至 `paf8_top.sv` 中 `paf8_buzzer(.alert_only(buzzer_alert_only))`）。
- 命令 `0x27`（`BUZZER_MODE`）：
  - 主机发送 `cmd = 0x27`, `len = 1`, `payload[0] ∈ {0, 1}`；合法返回 `0xA0`（`[0] = 0x27`）；`len != 1` 返 `0xAF reason=2`；`payload[0] > 1` 返 `0xAF reason=5`；
  - `wire buzzer_fire = accept && command == 8'h27 && length == 1 && payload[0] <= 1;`
  - 仅 `!rst_n` 时清 `0`，`buzzer_fire` 时锁存 `payload[0][0]`（不被 `config_fire` 或 `stop_fire` 清零，各状态随时可设并立即生效）。
- **固件版本约定**：当前工作树 `firmware_v6_8` 尚未在任何板卡烧录定版，统一将 `0x27` 纳入 `PAF8 v6.8`（`CAPS 6.8`）；若未来外部存在早期未含 `0x27` 的 `v6.8` 镜像，上位机禁止盲发探测，且对 `0x27` 收到明确 `0xAF reason=3` 拒绝时仅记不支持日志、绝不误停运行。

#### (3) Testbench、互操作与静态脚本同步
- **`sim/tb_paf8_buzzer.sv`**：接入 `reg alert_only = 0;`；按 `TICKS_PER_MS = 3` 将全部波形时长断言更新为 `90` 拍（30 ms，`REMINDER_TICKS` 仍为 `6000` 拍）；新增完整波形用例：
  1. `alert_only = 1` 时 `READY`/`STARTED`/`FINISHED` 与 `laser_active=1`（18500 拍）均严格 `n == 0`；
  2. `alert_only = 1` 时 `STOPPED` 响 2 声×90 拍、`ERROR` 响 3 声×90 拍；
  3. **在播打断**：普通音 `READY` 正在 `SOUND` 或两声 `GAP` 中、以及待播刚要转 `IDLE` 选 `chosen` 同拍切 `alert_only = 1` → 立即停声且无后续余声；
  4. **切换同拍报警**：切 `alert_only = 1` 同拍送 `STOPPED`/`ERROR` → 正常响完 2/3 声×90 拍；
  5. **切回无补播**：`alert_only = 1` 下送过 `READY` 与长时间 `laser_active=1`，再切回 `alert_only = 0` → 绝不补播之前的普通音或过期激光提醒。
- **`sim/tb_paf8_core.sv`**：新增 `0x27` 正反例（`0`/`1` ACK、长度 `0`/`2` 返 `reason=2`、值 `2` 返 `reason=5`、`CONFIG`/`STOP` 均不复位 `buzzer_alert_only`）。
- 同步核查 `firmware_v6_8/scripts/run_checks.ps1` 与 `tools/check_firmware.ps1`，确保新增用例纳入回归且不破坏 `790712d` / `37c34f1` 离线互操作检查。

### 1.3 上位机改动（`core/` & `ui/`）
- **`core/FpgaConfig.h/.cpp`**：`ControlConfig` 新增 `bool buzzerAlertOnly = false;`。
- **`core/Paf8Protocol.h/.cpp`**：`check(0x27, raw)` 校验通用 `0xA0` ACK（`payload[0] == 0x27`）。
- **`core/SerialTransport.h/.cpp`**：`SimulatedPaf8Firmware` 在 `minorVersion >= 8` 处理 `0x27`（支持测试注入 `0xAF reason=3` 模拟不支持），在 `minorVersion == 7` 返回 `0xAF reason=3`。
- **`core/FpgaController.h/.cpp`**：
  - 新增 `setBuzzerAlertOnly(bool alertOnly)`：记录目标值与待同步标记 `buzzerSyncPending_`，**连续快速切换自动合并为最新值**，由工作线程在 `ConnectedIdle` / `Running` 串行发送，**优先级低于 `STOP`、不饿死 `STATUS` 轮询**；
  - 连接 `v6.8` 握手成功进入 `ConnectedIdle`（或接管 `Running`）后自动下发一次同步；`Starting` 下发配置前也确保已同步；
  - **仅在收到合法 `0x27` ACK 后更新已生效提示，且 ACK 绝不覆盖 `view.report` 实测计数快照**；
  - **不支持隔离（防止误停任务）**：若连着 `v6.7`（`firmwareMinor < 8`）**绝不发 `0x27`**，仅本地保存并日志提示需 `v6.8`；若连着某 `v6.8` 但 `0x27` 收到明确 `0xAF` 拒绝（如 `reason=3`），仅日志报错提示固件不支持该设置、**绝不触发保护停机打断正在运行的任务**；只有真正的串口断链/超时才按既有链路故障策略保护停机。
- **`ui/ConfigStore.cpp`**：`schemaVersion: 2` 读写 `"buzzerAlertOnly"`（缺键默认 `false`）。
- **`ui/MainWindow.cpp`**：
  - 将 `checkBuzzerAlertOnly`（`蜂鸣器仅故障/急停报警`）**放在 `outputs` 锁定容器之外**（独立置于 `连接` 框下方或独立紧凑行），使其在 `ConnectedIdle` 与 `Running` 态**均可直接点击切换**（`Connecting`/`Stopping`/`Uncertain` 禁用）；
  - 勾选切换走独立通道：直接持久化并调 `controller->setBuzzerAlertOnly(...)`，**绝不触发表单校验、绝不重新编译时序或重置时序图视窗**！

---

## 2. 事项二：时序预览纯鼠标水平交互重构（`ui/TimingChart.h/.cpp`）

### 2.1 移除顶部导航与范围工具栏
- 彻底删除 `ui/TimingChart.cpp:35-70` 中的 `toolbar_`、`rangeStart_`、`rangeSpan_` 及全部 7 个按钮（`btnOverview`、`btnDetail`、`btnZoomIn`、`btnZoomOut`、`btnPanLeft`、`btnPanRight`、`btnApplyRange`）和 `applyRange()`。
- 保留 7 行通道标签、时间刻度轴、预热分界虚线与底部提示条；顶部坐标 `top = plan_->warmupBoundaryTicks ? 34 : 12`。

### 2.2 纯水平鼠标交互与数值安全规范（修补 `llround` 溢出与下溢风险）
1. **统一有效波形矩形 `QRect plotRect() const`**：绘制、滚轮缩放、左键拖动、双击全部共用同一个 `plotRect()`；仅当光标位于 `plotRect()` 内、且 `plan_` 有效、`plotRect().width() > 0`、`plotRect().height() >= 56` 时消费事件。
2. **鼠标滚轮纯水平缩放（`wheelEvent`）**：
   - 仅缩放水平时间轴（`start_`, `span_`），**7 行纵向中心与行高始终平分画布，绝不向四面八方放大**；
   - `const double steps = event->angleDelta().y() / 120.0;`：若 `steps == 0.0` 直接忽略不改动视窗；
   - 光标锚点比例 `double alpha = std::clamp(double(pos.x() - plot.left()) / double(plot.width()), 0.0, 1.0);`；
   - `long double anchor = static_cast<long double>(start_) + alpha * static_cast<long double>(span_);`
   - **安全取整顺序（防止 `INT64_MAX` 溢出！）**：
     - `const uint64_t maxSpan = limit();`（有限模式 = `sequenceEnd`；连续模式 = `INT64_MAX`）；
     - `const long double factor = std::pow(0.8L, static_cast<long double>(steps));`
     - `const long double scaled = static_cast<long double>(span_) * factor;`
     - **先检查非有限并钳位至 `[1.0L, static_cast<long double>(maxSpan)]`，再转换为 `uint64_t`**：
       ```cpp
       uint64_t newSpan = span_;
       if (!std::isfinite(scaled) || scaled >= static_cast<long double>(maxSpan))
           newSpan = maxSpan;
       else if (scaled <= 1.0L)
           newSpan = 1;
       else
           newSpan = static_cast<uint64_t>(std::llround(scaled));
       if (steps > 0 && newSpan == span_ && span_ > 1) --newSpan;
       if (steps < 0 && newSpan == span_ && span_ < maxSpan) ++newSpan;
       ```
     - **起点先在 `long double` 有符号域钳位再转 `uint64_t`（杜绝无符号下溢）**：
       ```cpp
       const long double maxStart = static_cast<long double>(maxSpan - newSpan);
       const long double rawStart = anchor - alpha * static_cast<long double>(newSpan);
       uint64_t newStart = rawStart <= 0.0L ? 0ULL
                         : rawStart >= maxStart ? (maxSpan - newSpan)
                         : static_cast<uint64_t>(std::llround(rawStart));
       ```
3. **鼠标左键纯水平拖动（`mousePressEvent` / `mouseMoveEvent` / `mouseReleaseEvent` / `focusOutEvent`）**：
   - 左键按在 `plotRect()` 内启动 `dragging_ = true`，记录 `dragStartX_` 与 `dragStartTick_`，切换为 `Qt::ClosedHandCursor`；
   - 拖动时**仅使用水平位移 `dx = pos.x() - dragStartX_`（纯竖直移动 `dx == 0` 严格保持 `start_` 不变！）**；
   - 时间偏移先在 `long double` 有符号域计算并钳位 `[0.0L, maxStart]` 再转 `uint64_t`，杜绝右拖越过 `0` 跳到末端；
   - 鼠标释放、丢失抓取（`focusOutEvent`）或 `setPlan()` 切换计划时一律立即终止 `dragging_ = false` 并恢复光标。
4. **左键双击恢复全览（`mouseDoubleClickEvent`）**：
   - 双击 `plotRect()` 调用 `overview()`（有限模式恢复 `[0, sequenceEnd]`；连续模式恢复 `[0, warmupBoundaryTicks + 4 * baseCycleTicks]`）。
5. **底部提示与测试迁移**：
   - `hint_` 更新为：`有限运行 X 周期 · 每周期 Y STEP · 滚轮水平缩放，按住左键左右拖动，双击恢复全览。`（无电机模式写 `无电机模式`）；
   - **必须同步迁移 `tests/UiSelfTest.cpp:107`**（原点击 `btnDetail` 改为向 `plotRect()` 中心发送 `QWheelEvent` 验证边沿可见，杜绝删除按钮后空指针崩溃）；
   - 暴露只读方法 `windowStart()`、`windowSpan()`、`plotRect()`、`rowGeometry(int row)`（供 F06 直接断言缩放前后 7 行中心与行高完全一致）。

---

## 3. 事项三：根治中途停止实测计数未刷新缺陷（421 vs 412，修补 `Starting` 串轮阻断项）

### 3.1 缺陷定位与实机证据边界
- 已证实：`core/FpgaController.cpp:161-162` 在 `STOP` 后虽主动读取了 `STATUS (0x24)`，但仅用于判断 `IDLE` 而未发布该帧；`paf8_channel.sv:23-25` 在 `STOP` 时保留 `emitted`，`START` 才重新清零；因此运行中按 1000 ms 轮询停留在 `412` 后中停，界面会一直停在 `412`。
- 证据边界：硬件 `emitted` 在脉冲上升沿计数，采集端统计实际接收并落盘的记录数，`STOP` 可能截短末脉冲；因现场那次未留原始末帧记录，**本修复解决的是“控制端丢弃停机末帧”的已证实缺陷，不承诺两端在任何硬件条件下永远零误差**，需在实机联调时按 §4.2 实机对照法核实闭环。

### 3.2 精确修复规则（严防 `Starting` 把上一轮计数误显到新一轮！）
1. **严格限定允许发布停机终值的来源（核心阻断项修补）**：
   - 进入 `Stopping` 前记录停机来源标志 `bool allowFinalPublish_ = false;` 与停机目标运行身份（`stopRunId_ = view.activeRunId`、`stopConnGen_ = view.connectionGen`）：
     - **仅当** 由外部主动停止（`stopRun()`，含点击停止运行、运行中点击断开、运行中点击关窗）且进入 `Stopping` 前处于 **`ControllerState::Running`**（包括本会话已收到 `START` ACK——哪怕尚未到首次轮询！——或已接管的 `takeover Running`）时，置 `allowFinalPublish_ = true`；
     - **以下情形一律 `allowFinalPublish_ = false`**：
       - 停机前处于 **`Starting`**（无论是 `CONFIG` 后、`ARMED`、还是 `START` 已写出但 ACK 未知/超时！此时板卡 `emitted` 可能仍残留上一轮计数，绝不能发布为本轮终值！停机成功后若 `startAttempted_ == true` 在消息中明确标注 `本轮启动未确认，最终计数未确认`）；
       - 异常中断自动急停（`work()` 的 `catch` 分支，以及 `work()` 内直接触发的**预热期提前计数异常保护停机**）；
       - 清除 `ARMED`、空闲 `ConnectedIdle` 停机（含自然 `DONE` 后再点停止）、未连接 `Disconnected` 临时急停、`Uncertain` 重试停机。
2. **停机成功与末帧归属分开判断 + 串口重开防护**：
   - 在 `confirm()` 中跟踪 `bool reopened = false;`（若循环中曾关闭并重开串口则置 `true`），同时保存成功确认那次 `0x24` 的 `Status finalStatus`、`Bytes finalRaw` 与 `Clock::time_point finalAt`；
   - 重新持锁后，在 `ok == true` 基础上单独校验末帧归属：
     `bool canPublish = allowFinalPublish_ && !reopened && stopRunId_ != 0 && finalStatus.runId == stopRunId_ && finalStatus.state == 0 && !finalStatus.fault && finalStatus.quiescent && view.connectionGen == stopConnGen_;`
   - 仅当 `canPublish == true` 时一起发布 `view.report = finalStatus; view.raw = finalRaw; view.receivedAt = finalAt; view.stale = false;`（随后若 `intent` 要求断开，`release()` 照常将其标记为 `stale = true` 历史数据）；
   - 若 `allowFinalPublish_ && !canPublish`（例如中途重开了串口或 `runId` 异常不匹配）：保留停机前最近可信观测不覆写，在停机日志中明确标注 `停机终值未确认（串口重开或 runId 不匹配）`。
3. **保持默认轮询周期 `pollMs = 1000 ms`**：不顺手修改 `pollMs`，确保测试与实机都能干净验证本修复本身的闭环效果。

---

## 4. 实施顺序、验收矩阵（F01–F08）与交付回执

### 4.1 推荐实施顺序（测试先行）
1. **先补反例测试用例**：在 `CoreTests.cpp` 补齐 `Starting` 串轮反例（上轮 421 → 新轮 `CONFIG`/`ARMED`/`START` ACK 未知时停止绝不显 421）与 `F01`/`F02`/`F03` 用例，在 `tb_paf8_buzzer.sv` 补齐在播打断与切回无补播用例。
2. **实现 `firmware_v6_8/`**：修改 `paf8_buzzer.sv`、`paf8_core.sv`、`paf8_top.sv`、`tb_paf8_buzzer.sv`、`tb_paf8_core.sv`、更新 `tools/check_firmware.ps1` 与 `firmware_v6_8/README.md` / `BUILD_AND_FLASH.md`，并确认不破坏 `firmware_v6_8/scripts/run_checks.ps1`。
3. **实现 `core/` & `ui/`**：修改 `FpgaConfig`、`Paf8Protocol`、`SerialTransport`、`FpgaController`、`ConfigStore`、`TimingChart`、`MainWindow`，同步迁移 `UiSelfTest.cpp:107` 并补齐 `F04–F07`。
4. **双环境回归、截图目视与回执交付**：执行 `tools/check_firmware.ps1`、`cmd /c build.cmd -Test`（PS 5.1）、`pwsh -NoProfile -File .\tools\build.ps1 -Test`（PS 7）与离线截图生成审查，核实隔离性后本地提交（不 push）并交付 `V2_4_EXECUTION_RECEIPT.md`。

### 4.2 必过验收矩阵（F01–F08 + 原有全套回归）

| 编号 | 归属层 | 场景与故障注入 | 必过断言 |
|---|---|---|---|
| **F01** | 核心 + UI 双层 | 固定同一 `runId`，等待界面稳定显示 `412`，推进模拟器至 `421`，在下次 `1000 ms` 轮询前主动调用 `stopRun(KeepConnected)`（不靠盲 sleep 碰运气） | 停机确认后 `STATUS` 原始帧、`snapshot().report->counts[7]`、`RunStatusPage` 表格均精确为 `421`、`state=0`、`!stale`；继续一次空闲探测后仍保持 `421` |
| **F02** | 核心层 | 1) **串轮反例**：上轮 `421`，新轮分别在 `CONFIG` 后、`ARMED`、`START` ACK 未知时停止；<br>2) `START` 已确认但首次轮询前停止；<br>3) 原有 T08 7 种异常（`88` 不被 `999` 覆写）、**预热提前触发保护停机**、`DONE` 后空闲停止、`runId` 不符、首轮失败重试成功、中途重开串口、两轮失败进 `Uncertain`、停止后断开（标 `stale`）与关窗 | 1) 均绝不将旧 `421` 标为新轮终值，并提示未确认；<br>2) 允许发布可信末帧；<br>3) 各类异常/重开/错 `runId` 均不污染原可信观测，预热保护独立断言通过，原有 `DONE` 保留 |
| **F03** | 核心 + UI | 连 `v6.8` 自动同步 `0x27`；空闲与**运行中**均可点击 `checkBuzzerAlertOnly`；快速反复切换合并为最新值；切换后立即停机（STOP 优先）；模拟 `0x27` 返回 `0xAF reason=3` 不误停运行任务；`0x27` ACK 不覆盖 `report` 计数；连 `v6.7` 不发 `0x27` 且友好提示；切换不触发表单重编译或时序视窗重置 | 全部断言通过，重连后正确重新同步 |
| **F04** | Qt 测试层 | `ConfigStore` 读写 `buzzerAlertOnly = true / false`，以及读取缺键的旧 `v2` / `v1` JSON | 往返准确，缺键默认 `false` 不报错；`paf8_core` 仍零 Qt 依赖 |
| **F05** | UI 层 | 检查 `TimingChart` 子控件与 `UiSelfTest` 迁移 | 原 7 按钮与 2 输入框均不存在；无空指针引用；顶部预热标注不遮挡（含 `1060×660` 最小窗口） |
| **F06** | UI 层 | 向 `plotRect()` 发送正/负/零增量 `QWheelEvent`，测极限 `1 tick` 与连续模式 `INT64_MAX` 上界 | 未触边时锚点误差 `<= 1 tick`，触边合法钳位无溢出；零增量不改视窗；缩放前后 7 行中心与行高完全一致 |
| **F07** | UI 层 | 左键按住纯竖直拖、左右混合拖、拖至左右边界、释放/切换计划中止拖动、双击 `plotRect()` | 纯竖拖 `windowStart()` 严格不变；右拖越过 `0` 钳位 `0` 不下溢；双击恢复全览（连续模式恢复 `B + 4 × baseCycleTicks`） |
| **F08** | 固件静态 + 隔离 | `tools/check_firmware.ps1`、双环境 `build.cmd -Test` / `pwsh` 7、主工作树检查 | 核对 `paf8_buzzer.sv`（30 ms、先过滤后选 `chosen`、在播打断）、`paf8_core.sv`（`0x27`）、`tb_paf8_buzzer.sv`（90 拍全用例）、`tb_paf8_core.sv`、`DRIVE 16`、`v6.8` 无电机全部就绪；两环境退出码 `0`；主工作树与 `Z:\scz\正点原子` 零变更 |

### 4.3 交付回执要求（`V2_4_EXECUTION_RECEIPT.md`）
回执须严格分 4 栏证据记录，缺少现场数据项保留 `待验证`：
1. **静态检查**：新 commit SHA（基于 `37c34f1`）、`paf8_buzzer.sv` / `paf8_core.sv` / `tb_*` 逐项核对、`paf8_core` 零 Qt 核实、`PAimage_FPGA_Minimal.exe` 大小与 SHA-256。
2. **本机离线测试**：`check_firmware.ps1`、PS 5.1 与 `pwsh` 7 双环境测试退出码与日志、F01–F08 与既有全套回归结果、离线截图（含无工具栏全览/缩放后边沿/最小窗口预热标注不遮挡/独立蜂鸣器开关）目视审查结论、隔离性复核。
3. **待 Vivado 机器执行（RTL 仿真与综合烧卡）**：运行 `firmware_v6_8/scripts/run_checks.ps1`（含 `tb_paf8_buzzer` 30 ms/`alert_only` 与 `tb_paf8_core` `0x27`/无电机）、综合核对 `DRIVE 16`、打包校验 `BOOT.bin` 并刷卡。
4. **待实机联调验证**：
   - **停机计数闭环**：同一次运行记录固件版本、实际触发频率、`runId`、停止前轮询值、`STOP` 后首个有效 `IDLE STATUS` 原始帧、界面实测计数、采集端排空后的记录数及文件字节折算依据；在轮询刚结束与下次轮询前分别多次中停，并加一次自然完成对照（明确判定分支：末帧=界面=采集端则闭环通过；末帧≠采集端则核查 `DAQ_SYNC` 沿、末脉宽、采集缓存与文件换算，绝不用固定补差估算）。
   - **蜂鸣器与 16 mA 电平**：实听 30 ms 鸣响与仅故障/急停报警模式（分别验证正常起停/激光提醒静默、急停/故障鸣响、运行中切换不中断输出）；示波器核对 16 mA 触发高电平与 A09 高低有效极性。
