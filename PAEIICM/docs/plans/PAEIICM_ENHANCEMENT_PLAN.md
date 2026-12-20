# PAEIICM 功能改进与体验优化落地方案（面向执行代理）

- **文档状态**：已吸收独立复核意见 [PAEIICM_ENHANCEMENT_REVIEW.md](PAEIICM_ENHANCEMENT_REVIEW.md)，并完成源码级数学复算，可直接交付执行代理实施。
- **基线分支 / 提交**：`control/paeiicm` @ `c433088`（标签 `paeiicm/v1.0.0`）
- **唯一可写工作目录**：`D:\Antigravity\PAEFPGAMODULE\worktrees\pae-realtime-control\PAEIICM`
- **版本号策略**：**本轮不修改版本号**（不改 `CMakeLists.txt` 的 `VERSION 1.0.0`、不改 `CHANGELOG.md` 发行号、不打新 tag、不执行 `git push`）；版本号与发布动作待全部改动和复核完成后由用户决定。
- **固件范围**：**零固件改动**（`firmware_v6_8/` 保持只读，`PAF8 v6.8` / `v6.7` 协议完全兼容）。

---

## 0. 执行代理硬性约束（必读）

1. **目录零侵入**：所有代码、资源、测试与文档改动必须严格限定在 `PAEIICM/` 内部。禁止修改 `PAERealtimeImaging` 仓库根目录文件（含根 `.gitignore`、`README.md`、`MC_410T_MultiCard/` 等），禁止触碰 `D:\Antigravity\PAEFPGAMODULE` 主工作区或 `worktrees\minimal-refactor`。
2. **`paf8_core` 纯洁性**：`PAEIICM/core/` 必须保持纯 C++17 + Win32 系统库（本轮仅允许新增链接系统自带 `setupapi`、`advapi32`），严禁引入 `Qt6::SerialPort` 或任何 Qt 头文件，严禁直接读写磁盘配置。
3. **只读保护**：禁止读写用户真实配置 `%LOCALAPPDATA%\PAEIICM\config.json`、`%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json` 或旧联合程序 `PAimage_FPGA\fpga_axes_v7.ini`。所有自动化测试与截图必须使用临时沙盒 `--config <temp>`。
4. **编译与双壳回归**：`-Wall -Wextra -Werror` 零警告；交付前必须在 `PAEIICM/` 同时跑通 `cmd /c build.cmd -Test`（PowerShell 5.1）与 `pwsh -NoProfile -File .\tools\build.ps1 -Test`（PowerShell 7）。
5. **实机边界**：离线仿真不可替代示波器与真实串口验证。交付回执必须严格分离「离线已验证项」与「待实机核验项」。
6. **交付产物**：完成后在 `PAEIICM/docs/plans/PAEIICM_ENHANCEMENT_RECEIPT.md` 写入四栏式交付回执（计划项 / 实际改动与文件行号 / 离线测试命令与原始结果 / 待实机核验项），并在本地 `control/paeiicm` 分支提交干净 commit（**不推送**）。

---

## 1. 改动总览（9 项）

| 编号 | 分类 | 项目 | 主要修改文件 |
| --- | --- | --- | --- |
| **C1** | 核心需求 | 串口选择下拉列表 + 展开即时刷新 + `WM_DEVICECHANGE` 热插拔差集播报 | `CMakeLists.txt`、`core/SerialTransport.*`、`ui/PortComboBox.*`（新增）、`ui/MainWindow.*`、`resources/styles.qss` |
| **C2** | 核心需求 | 激光预热起点改为最早发出的首路激光外触发 CLK（`min(active CLK.delay)`） | `core/Paf8Protocol.*`、`ui/MainWindow.cpp`、`PROJECT_STATUS.md`、`README.md` |
| **P1-1** | 后端效率 | `FpgaController` 统一持锁发布原子 `revision_`，消除空闲态 40 Hz 锁与深拷贝 | `core/FpgaController.*`、`ui/MainWindow.*` |
| **P1-2** | 前端交互/效率 | 串口与时序错误/编译彻底解耦、`TimingChart` 同计划保视口、非 fast 模式 100 ms 防抖 | `ui/MainWindow.*`、`ui/TimingChart.*` |
| **P1-3** | 前端渲染效率 | `TimingChart` 密集脉冲批处理绘制（合并色带 `fillRect` + 批量 `drawLines`） | `ui/TimingChart.cpp` |
| **P1-4** | 前端易用性 | 报错自动滚入视口；`START` 确认后发布计划摘要，`RunStatusPage` 4 列与正式窗口计时 | `core/FpgaController.*`、`ui/MainWindow.*`、`ui/RunStatusPage.*` |
| **P2-5** | 时序图交互 | 鼠标悬停时间游标读数（细缩放附 ticks）+ 右键快捷跳转（全览/首周期/预热边界 B） | `ui/TimingChart.*` |
| **P2-6** | 后端串口效率 | `Win32SerialTransport::exchange()` 仅在成功后缓存 `COMMTIMEOUTS` | `core/SerialTransport.*` |
| **P2-7** | 表格防误填 | `ChannelTable` 频率/脉宽/延迟动态 Tooltip（与编译器一致的先相加后取整公式） | `ui/ChannelTable.*`、`ui/MainWindow.cpp` |

---

## 2. 逐项实现规格

### 2.1 C1：串口下拉列表、严格端口解析与热插拔识别

#### A. 核心层串口枚举与去重合并（`CMakeLists.txt`、`core/SerialTransport.*`）
1. `CMakeLists.txt`：将 `target_link_libraries(paf8_core PRIVATE kernel32)` 改为：
   ```cmake
   target_link_libraries(paf8_core PRIVATE kernel32 setupapi advapi32)
   ```
2. `core/SerialTransport.h` 新增结构与纯函数接口：
   ```cpp
   struct SerialPortInfo
   {
       std::string port;        // 规范大写端口名，如 "COM7"
       std::string description; // UTF-8 设备友好名，如 "USB-SERIAL CH340"；无描述时为空
   };
   struct PortEnumResult
   {
       bool ok = true;
       std::vector<SerialPortInfo> ports;
       std::string error;
   };
   // 严格校验整串 COM 端口名（去首尾空白，匹配 ^[Cc][Oo][Mm][1-9][0-9]*$），成功返回大写 "COM<n>"，失败返回空串
   std::string normalizeComPort(const std::string &raw);
   // 可独立单测的纯合并排序函数：合并 SetupAPI 与 SERIALCOMM 来源，去重并按 COM 数字升序
   std::vector<SerialPortInfo> mergeSerialPorts(const std::vector<SerialPortInfo> &setupPorts,
                                                const std::vector<std::string> &regPorts);
   // 实时枚举当前在线串口（区分“枚举失败”与“成功但为空列表”）
   PortEnumResult enumerateSerialPorts();
   ```
3. `core/SerialTransport.cpp` 实现细节：
   - **宽字符 UTF-8**：使用 `SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT)`、`SetupDiOpenDevRegKey` + `RegQueryValueExW(L"PortName")`、`SetupDiGetDeviceRegistryPropertyW(SPDRP_FRIENDLYNAME / SPDRP_DEVICEDESC)`，以及 `RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", ...)` + `RegEnumValueW`，所有宽串统一经 `WideCharToMultiByte(CP_UTF8, ...)` 转 UTF-8。
   - 友好名尾部如包含 `(COM7)`（不区分大小写）则剥离重复后缀并去首尾空白。
   - 仅当 **两个枚举来源均失败**（注意 `SERIALCOMM` 在无任何串口机器上返回 `ERROR_FILE_NOT_FOUND` 属于正常空集而非失败）时返回 `ok = false` 并填充 `error`；其余情况返回 `ok = true`。
   - `Win32SerialTransport::open()` 直接复用 `normalizeComPort()` 保持校验规则与前端完全一致。

#### B. 严格端口解析规则（所有入口统一）
- 下拉选择项时：**只读 `itemData(index, Qt::UserRole).toString()`**，并立刻将内部编辑框文本置为纯规范端口名（如 `"COM7"`）。
- 手工输入文本时：去首尾空白后调用 `paf8::normalizeComPort()` 做**整串匹配** `^[Cc][Oo][Mm][1-9][0-9]*$` 后转大写。
  - **必须拒绝**：`""`、`"COM0"`、`"COM07"`、`"COM7-备用"`、`"COM7 · USB-SERIAL CH340"`（手输带描述）、`"LPT1"`。
  - **允许保留**：合法格式但当前未接入的离线口（如已保存的 `"COM3"` 拔线后仍保留在编辑框并可保存配置）。
- **所有入口共用**：连接 (`connectAsync`)、未连接态直接 STOP (`DirectUnconnected`)、离线检查/配置保存均使用同一 `resolvedPort()` 结果。已连接及 `Uncertain` 状态保持禁用 `portCombo` 且继续使用控制器锁定的 `view.port`。

#### C. `PortComboBox` 与热插拔刷新（新增 `ui/PortComboBox.h/.cpp`、更新 `ui/MainWindow.*`、`resources/styles.qss`）
1. `PortComboBox : public QComboBox`：
   - 对象名 `portCombo`，`setEditable(true)`、`setInsertPolicy(QComboBox::NoInsert)`，内部 `lineEdit()` 对象名保留 `portEdit`。
   - 构造支持注入 `PortEnumerator` 回调（`std::function<paf8::PortEnumResult()>`，默认 `paf8::enumerateSerialPorts`）。
   - 下拉列表条目显示：`description.empty() ? "COM7" : "COM7 · " + description`，`Qt::UserRole` 存 `"COM7"`；`view()->setMinimumWidth(320)`。
   - **刷新期间信号与状态完全冻结**：
     - `populate(const std::vector<paf8::SerialPortInfo> &ports)` 执行期间，同时使用 `QSignalBlocker` 屏蔽 `PortComboBox` 与 `lineEdit()` 信号；
     - 刷新前保存 `editText`、`cursorPosition`、`selectionStart` / `selectedText().size()`（含空字符串状态），重建下拉项后精确还原原文、光标与选区；绝不因列表从空变多、已选口拔出或排序变化而改写编辑框文本或置 `dirty`。
   - **状态分层（防漏报/重复播报）**：
     - 维护两份独立状态：
       1. `displayedPorts_`（当前下拉框展示列表）；
       2. `loggedPorts_`（上次已完成热插拔差集播报的端口表，`std::map<QString, QString>`）。
     - 启动初始化时执行一次静默刷新，同时初始化 `displayedPorts_` 与 `loggedPorts_`（不写热插拔日志）。
     - `showPopup()` 中先触发一次仅更新 `displayedPorts_` 的刷新（**不修改 `loggedPorts_`**），再调用基类 `QComboBox::showPopup()`。
     - `MainWindow::nativeEvent` 捕获 Windows `WM_DEVICECHANGE`（`wParam == DBT_DEVNODES_CHANGED || DBT_DEVICEARRIVAL || DBT_DEVICEREMOVECOMPLETE`），启动 `250 ms` 单次防抖定时器 `deviceDebounce_`；到期后调用 `refreshPortsWithLog()`：
       - 若 `result.ok == false`：**保留上次可信的 `displayedPorts_` 与 `loggedPorts_`**，记录一条枚举失败日志，**绝不把所有旧端口误报为拔出**；
       - 若 `result.ok == true`：更新 `displayedPorts_`，对比 `result.ports` 与 `loggedPorts_` 输出差集日志（`检测到新串口：COM7（USB-SERIAL CH340）` / `串口已拔出：COM7`），最后更新 `loggedPorts_`。
     - 即使设备插入后 250 ms 内用户抢先点开下拉框，250 ms 防抖到期时仍会准确播报且**恰好播报一次**新增日志！
     - 为方便离线单测，在 `MainWindow` 提供测试可调用的 `triggerDeviceChangeForTest()`（走同一 `250 ms` 防抖逻辑）或 `handleDeviceChangeNow()`。
2. `resources/styles.qss`：为 `QComboBox#portCombo` 添加样式，复用 `:/icons/arrow_combobox.png` 与 `:/icons/arrow_combobox_hover.png`。

---

### 2.2 C2：激光预热起点改按首路激光外触发 CLK 计算

#### A. 统一时间定义与核心实现（`core/Paf8Protocol.h` / `core/Paf8Protocol.cpp`）
以 FPGA 接受 `START` 为零点，`F = 50,000,000 ticks/s`，`T = baseCycleTicks`：
- 仅在 `c.waitsForLaser() && c.warmup.enabled` 时启用预热：
  - `R = out.laserRefTick` = 已启用 `clk ∈ {3, 5}` 中**最小**的首沿延迟 `a[clk].delay`；
  - `Wticks = out.warmupRequestedTicks = std::max<uint64_t>(1, uint64_t(std::ceil(w * kClockHz)))`；
  - `B = out.warmupBoundaryTicks = ((R + Wticks + T - 1) / T) * T`；
  - 实际等待 ticks = `B - R`；对齐增量 ticks = `B - R - Wticks`；
  - 首 STEP / DAQ = `B + 各自原始 delay`；
  - 有限计划截止 `sequenceEnd = B + ceil(N / P) * T`。
- `Compiled` 新增字段 `uint64_t warmupRequestedTicks = 0;`（以及 `bool staggeredLasers = false;` 或直接在 UI 通过 `p.pulses[3].period && p.pulses[5].period && p.pulses[3].delay != p.pulses[5].delay` 判定）。
- 保留 `baseCycleTicks` 规则（电机优先、其次 DAQ、仅激光取最短有效 Q 周期）、64 位加法与溢出检查、正式窗口完整脉冲校验、`CONFIG` 高位偏移 `139/223` 及 `MOTION` 偏移 `46`。
- 同步更新 `core/Paf8Protocol.cpp:121-122` 处旧注释（`First Q` → `First active laser CLK`）。

#### B. 前端摘要文案（整数 ticks 精确判定对齐，`ui/MainWindow.cpp`）
- 严禁直接比较浮点 `B` 与 `W`！使用整数 ticks：`actualWait = B - R`，`alignDelta = B - R - Wticks`：
  - `R == 0 && alignDelta == 0`：
    `预热等待 B = 5.000 s（自首路激光外触发 CLK 起算）`
  - `R > 0 && alignDelta == 0`（例：`R = 0.500 s, W = 0.100 s, T = 0.100 s` → `B = 0.600 s`）：
    `首 CLK 0.500 s · 实际等待 0.100 s · 正式窗口起点 B = 0.600 s`（**不误报向上对齐进位**）
  - `alignDelta > 0`：
    `首 CLK %1 s · 实际等待 %2 s · 正式窗口起点 B = %3 s（输入 %4 s，按基准周期向上对齐）`
- 若双激光均启用且 `a[3].delay != a[5].delay`，追加提示：`双激光首 CLK 存在偏置，以上等待以最早一路起算，较晚一路至 B 的等待略短。`
- 保留提示：`定时到达不代表实测光强已稳定。`
- 同步更新 `PAEIICM/PROJECT_STATUS.md` §3.4 与 `PAEIICM/README.md` 的现行预热定义；**不改写** `docs/history/` 或 `docs/checkpoints/` 历史归档文件。

---

### 2.3 P1 全部 4 项实现规格

#### P1-1：`FpgaController` 统一原子 `revision_` 发布与零拷贝快路径（`core/FpgaController.*`、`ui/MainWindow.*`）
1. 在 `FpgaController` 新增 `std::atomic<uint64_t> revision_{0};` 与私有持锁方法：
   ```cpp
   void bumpRevision()
   {
       ++view.revision;
       revision_.store(view.revision, std::memory_order_release);
   }
   ```
   并将现有 3 处 `++view.revision`（`FpgaController.cpp:38, 285, 326`）全部统一替换为 `bumpRevision()`。
2. 公开无锁只读方法：`uint64_t currentRevision() const noexcept { return revision_.load(std::memory_order_acquire); }`。**不引入第二份原子 `state_`**。
3. 在 `MainWindow` 中新增 `paf8::ControllerSnapshot lastSnapshot_;` 与 `QElapsedTimer phaseThrottle_;`（以及仅用于测试观测的计数器 `uint64_t snapshotCalls_ = 0, phaseRefreshCalls_ = 0;`）：
   - `MainWindow::refresh()` 开头：
     ```cpp
     const uint64_t cur = bridge.controller.currentRevision();
     if (revision == cur)
     {
         if (lastSnapshot_.state == S::Running && !lastSnapshot_.takeover &&
             (!phaseThrottle_.isValid() || phaseThrottle_.elapsed() >= 100))
         {
             phaseThrottle_.restart();
             ++phaseRefreshCalls_;
             status->refreshPhase(lastSnapshot_);
         }
         return;
     }
     auto s = bridge.controller.snapshot();
     ++snapshotCalls_;
     lastSnapshot_ = s;
     revision = s.revision;
     ```
   - 保留 `MainWindow.cpp:333` 保存后 `revision = UINT64_MAX;` 的强制全量刷新。

#### P1-2：串口与时序错误彻底解耦、`TimingChart` 保视口、输入防抖（`ui/MainWindow.*`、`ui/TimingChart.*`）
1. **双错误独立状态**：`MainWindow` 维护 `QString portError_;` 与 `QString timingError_;` 以及 `std::optional<paf8::Compiled> lastValidPlan_;`。
   - `onPortEdited()`：仅标记 `dirty = true`，校验 `portCombo` 当前文本更新 `portError_`（合法则清空 `portError_`，非法则置错），更新错误标签/状态栏与 `parameters()`，**绝不调用 `Paf8Protocol::compile()`，绝不修改 `timingError_`，绝不清空或重置 `TimingChart`**！
   - `evaluate()`：仅校验与编译时序参数更新 `timingError_`（并将 `portError_` 单独合并展示），因此：
     - 串口非法但时序合法时：`TimingChart` 仍可继续预览；
     - 修正串口清空 `portError_` 时：不会误清除已有的 `timingError_` 或有效视口。
   - 展示合并函数 `renderFormErrors()`：同时存在两个错误时以分号或换行合并显示，仅当两者均为空时隐藏 `motor->error`。保存或启动（`save == true`）要求 `portError_.isEmpty() && timingError_.isEmpty()`。
2. **`TimingChart::setPlan()` 同计划保视口**：
   - 新增 `sameTiming(const paf8::Compiled &a, const paf8::Compiled &b)` 比较 8 路 `pulses`（`period`/`width`/`count`/`delay`/`activeLow`）、`cycleTicks`、`groupSize`、`groupGap`、`sequenceEnd`、`warmupBoundaryTicks`、`groups`、`hasMotor`、`clockwise`。
   - 若 `plan_ && plan && sameTiming(*plan_, *plan)`，仅赋值 `plan_ = plan;` 并 `update()`，**不调用 `overview()`、不打断视口缩放**。
3. **非 `fast` 模式 100 ms 防抖**：
   - `MainWindow` 保存 `bool fastMode_` 与单次 `QTimer evalDebounce_`（`100 ms`）。
   - 文本框编辑（`MotorParamPanel`、`ChannelTable`、`seconds`）连接到 `scheduleEvaluate()`：标记 `dirty = true`、`parameters()`；若 `fastMode_` 则同步调 `evaluate()`，否则 `evalDebounce_.start(100)`。
   - 开关复选框（`motorOn`/`laser`/`laser1`/`laser2`/`daq`/`warmup`）与方向按钮保持即时同步调用 `evaluate()`。
   - `evaluate(bool save, bool run)` 入口无条件 `evalDebounce_.stop()`，保证点击“离线检查”/“开始运行”立即同步提交当前表单文本且 100 ms 后绝不会二次覆盖；保存失败与待确认 v1 迁移仍严格阻止启动。

#### P1-3：`TimingChart` 密集脉冲批处理绘制（`ui/TimingChart.cpp`）
- 改造 `TimingChart.cpp:306-321` 的密集回退分支：
  - 逐列 `x = 0 .. w - 1` 保持完全相同的 `begin`/`end`/`index`/`started`/`next`/`rise`/`level`/`hasTransition` 计算；
  - 将连续 `hasTransition == true` 的列合并成区间 `[bandStart, bandEnd]`：
    - 长度 `>= 2` 列记入 `QVector<QRect> bands`（`QRect(left + bandStart, high, bandEnd - bandStart + 1, low - high + 1)`），用 `p.fillRect(r, line)` 填充；
    - 单列竖线记入 `QVector<QLine> lines`；
  - 将每列对应的 `[left + x, level] -> [left + x + 1, level]` 连续相同 `level` 水平段合并为单条长 `QLine` 记入 `lines`，最后一次 `p.drawLines(lines)` 批量提交。
  - 在 `TimingChart` 提供仅供测试观测的 `lastPaintStats()`（`drawCallCount`、`bandRectCount`、`lineCount`），便于回归测试核验性能收益。

#### P1-4：报错自动滚入视口 + `START` 确认后发布计划摘要与正式窗口计时（`core/FpgaController.*`、`ui/MainWindow.*`、`ui/RunStatusPage.*`）
1. **报错滚动可见**：
   - `MainWindow` 保留 `QScrollArea *paramScroll_` 成员；
   - 仅当 `save == true`（点击“离线检查”或“开始运行”）触发校验失败且 `motor->error->isVisible()` 时，调用 `motor->layout()->activate(); paramScroll_->ensureWidgetVisible(motor->error, 8, 12);`；**普通文本编辑不抢占用户滚动位置**。
2. **`ControllerSnapshot` 计划摘要生命周期（严格对齐 `START` 确认）**：
   - `ControllerSnapshot` 新增：
     ```cpp
     bool hasPlanSummary = false;
     bool plannedFinite = false;
     uint64_t plannedSequenceEnd = 0;
     std::array<uint8_t, 8> plannedActive{};
     std::array<uint32_t, 8> plannedCounts{};
     ```
   - 生命周期规则（严格逐条实现）：
     | 事件 | 行为 |
     | --- | --- |
     | `startRun()` 被门控拒绝（非空闲 / `v6.7` 无电机拦截等） | **不修改**已有 `hasPlanSummary` / `report` / `planned*` |
     | `startRun()` 受理进入 `Starting` | 暂存 `plan`，清空 `view.hasPlanSummary = false`、`view.plannedFinite = false`、`view.plannedSequenceEnd = 0`、`view.plannedActive.fill(0)`、`view.plannedCounts.fill(0)` 及 `view.report.reset()`（此时状态表计划列显示 `"—"`） |
     | 本地 `START (0x22)` ACK 确认成功（`FpgaController.cpp:374-375`） | 在进入 `Running` 的同一次持锁发布中填充：`view.hasPlanSummary = true`、`view.plannedFinite = (plan.groups > 0)`、`view.plannedSequenceEnd = plan.sequenceEnd`，对 `g = 0..7` 写入 `view.plannedActive[g] = (plan.pulses[g].period != 0)` 与 `view.plannedCounts[g] = plan.pulses[g].count` |
     | `Starting` 中取消、拒帧、ACK 超时、新连接 `connectAsync`、或 `takeover` 接管 | `view.hasPlanSummary = false`，绝不将旧计划或旧计数配对给新轮次 |
     | `DONE` 或正常中途 `STOP` | 保留本轮已确认的 `hasPlanSummary` 与 `planned*`；仅当既有末帧校验通过才更新 `report` 实测终值 |
3. **`RunStatusPage` 展示规范（`ui/RunStatusPage.*`）**：
   - `statusTable` 改为 4 列：`{"输出通道", "引脚", "实测计数", "计划计数"}`（**列 2 保持实测计数不变**，列 3 为计划计数；列 3 表头 Tooltip 注明“有限运行的计划计数包含预热脉冲”）。
   - 行映射严格按 `const int g = paf8::visible[row];`（第 5 行对应 Ch7 `DAQ_SYNC`）：
     - `!s.hasPlanSummary`：`"—"`；
     - `!s.plannedActive[g]`：`"未启用"`（浅灰 `#75879a`）；
     - `s.plannedFinite`：`QString::number(s.plannedCounts[g])`；
     - `!s.plannedFinite`：`"连续 (∞)"`。
   - `refreshPhase(s)` 在 `Running && !s.takeover` 时：
     - `elapsed = (steady_clock::now() - s.runOrigin)`（秒），`warmupSec = double(s.warmupBoundaryTicks) / kClockHz`；
     - 若 `warmupSec > 0 && elapsed < warmupSec`：显示 `激光预热中（估算剩余 %1 s，依据实际等待 B）· 仅激光输出，电机与 DAQ 等待中`；
     - 否则进入正式运行：
       - 若 `s.hasPlanSummary && s.plannedFinite`：
         - 分子：`formalElapsed = std::max(0.0, elapsed - warmupSec)`；
         - 分母：`formalTotal = double(s.plannedSequenceEnd - s.warmupBoundaryTicks) / kClockHz`；
         - 精度：`int prec = formalTotal < 10.0 ? 2 : 1;`（确保 A2 等 `0.25 s` 短计划显示 `0.00 / 0.25 s` 不被四舍五入失真）；
         - 显示：`正式运行中 · 已运行 %1 s / 预计 %2 s`。
       - 若 `s.hasPlanSummary && !s.plannedFinite`：
         - 显示：`正式运行中（连续）· 已运行 %1 s`（不显示预计截止）。
     - 若 `s.takeover`：不推算本地运行时间或预计截止。

---

### 2.4 P2 全部 3 项实现规格

#### P2-5：`TimingChart` 悬停游标读数 + 右键快捷跳转（`ui/TimingChart.*`）
1. **游标时间映射与格式化**：
   - 启用 `setMouseTracking(true)`，新增 `std::optional<int> hoverPx_`（在 `leaveEvent()`、离开 `plotRect()` 但仍在控件内、及 `setPlan(std::nullopt)` 时清零；左键拖动期间同步更新或隐藏清晰无残影）。
   - 复用与渲染完全一致的整数像素→tick 映射：`tickAt(px) = start_ + span_ / w * px + (span_ % w) * px / w`（对连续模式接近 `INT64_MAX` 无溢出）。
   - 读数胶囊显示格式：
     - `us < 1000`：`t = %.2f μs`；`1000 <= us < 1e6`：`t = %.3f ms`；`us >= 1e6`：`t = %.6f s`；
     - **精细缩放保护**：当 `span_ < 5000`（窗口 `< 100 μs`）时，在括号内追加精确时钟计数，例如 `t = 5000100.00 μs (250005000 ticks)`，确保相邻 `20 ns` (1 tick) 可清晰区分！
     - 胶囊靠右边缘时自动翻至游标左侧不裁切。
2. **右键快捷定位与公开跳转方法**：
   - 新增公开方法（便于离线自测直接验证）：
     - `void jumpOverview()` → `overview()`；
     - `void jumpFirstCycle()` → `setWindow(0, std::min<uint64_t>(limit(), std::max<uint64_t>(1, uint64_t(plan_->baseCycleTicks))))`；
     - `void jumpWarmupBoundary()` → 仅当 `plan_ && plan_->warmupBoundaryTicks > 0` 时生效：
       - **防 32 位溢出**：`const uint64_t base = std::max<uint64_t>(1, uint64_t(plan_->baseCycleTicks));`
       - `const uint64_t targetSpan = std::min<uint64_t>(limit(), base <= UINT64_MAX / 2 ? base * 2ULL : UINT64_MAX);`
       - `const uint64_t half = targetSpan / 2;`
       - `const uint64_t b = plan_->warmupBoundaryTicks;`
       - `const uint64_t start = b > half ? b - half : 0;`
       - `setWindow(start, targetSpan);`（`setWindow` 内部已钳位 `start <= limit() - span_`）。
   - `contextMenuEvent` 仅在 `plan_` 有效且点击位于 `plotRect()` 内时弹出 `QMenu`（`恢复全览` / `跳转首周期` / `跳转预热边界 B`，`B == 0` 时禁用第三项）。

#### P2-6：`Win32SerialTransport::exchange()` 超时缓存（`core/SerialTransport.*`）
- 在 `Win32SerialTransport` 增加私有成员 `uint32_t cachedReadTimeoutMs_ = 0;` 与可测试辅助接口（可将超时缓存状态机封装为极轻量的 `struct ReadTimeoutCache` 或成员函数，支持单测注入 mock setter）：
  - `open()` 成功后置 `cachedReadTimeoutMs_ = 20`；`close()` 置 `cachedReadTimeoutMs_ = 0`。
  - `applyReadTimeout(uint32_t ms)`：若 `ms == cachedReadTimeoutMs_` 直接返回；否则调用 `SetCommTimeouts(handle_, &t)`（保持 `ReadIntervalTimeout = 20`、`WriteTotalTimeoutConstant = 100` 不变），**仅在 `SetCommTimeouts` 返回非零成功后才更新 `cachedReadTimeoutMs_ = ms`**；失败时保持旧缓存并抛出原 `serialError(...)`。
  - `exchange()` 入口调用 `applyReadTimeout(20)`；循环内仅当 `remaining < 20` 调用 `applyReadTimeout(static_cast<uint32_t>(remaining))`。保留 900 ms 总截止、写超时与 `cancel` 逻辑。

#### P2-7：`ChannelTable` 动态 Tooltip（`ui/ChannelTable.*`、`ui/MainWindow.cpp`）
- 新增 `ChannelTable::updateTooltips(uint32_t motorStepsPerCycle)`（构造、每次 `mirror()`、通道文本变动及 `stepsPerCycle` 变动时调用）：
  - **频率框**：有效正数 `hz` → 显示 `周期 <ms/μs>`；当 `g == 0` 且 `motorStepsPerCycle > 1` 时，明确区分并同时显示：`基准周期 <T> · 组内 STEP 间隔 <T/P>（每周期 P STEP）`；非法值提示 `请输入正数周期频率 (Hz)`。
  - **脉宽框**：有效正数 `w` → 显示 `脉宽 <w> μs = <llround(w * 50)> ticks (20 ns/tick)`；非法值提示 `请输入正数宽度 (μs)`。
  - **延迟框**：
    - `g == 0`：`首脉冲延迟（须 ≥ 0.02 μs 用于 DIR 建立，建议 ≥ 100 μs）`；
    - `g == 3 || g == 5`：`外触发首沿延迟（激光预热基准取已启用激光器中最早的首 CLK 沿）`；
    - `g == 4 || g == 6`：按 `Paf8Protocol.cpp:33-38, 86-87` **先将同组外触发延迟与本 Q 延迟相加再乘 50 取整**：`ticks = llround((extUs + qUs) * 50.0)`，显示 `相对同组外触发偏移；绝对首沿 = <ext> + <q> = <sum> μs (<ticks> ticks)`（如 `0.01 + 0.01 = 0.02 μs (1 tick)`）；任一值无效时给出清晰提示；修改同组 CLK 延迟框时联动刷新 Q 延迟框 Tooltip！
    - `g == 7`：`相对基准周期起点的首沿延迟（启用预热时自动叠加正式窗口起点 B）`。

---

## 3. 完整离线回归矩阵（必须全部编码实现并通过）

### 3.1 `tests/CoreTests.cpp` 必测用例

#### A. C2 预热矩阵（以 `makeDefault()` 为起点，显式打开预热，`P=1, N=5`，电机与 DAQ 均开启，首延迟各 `100 μs`，默认 `CLK=0, Q=100 μs`）

| 编号 | 输入变化 | 必须断言的结果 |
| --- | --- | --- |
| **A1** | `10 Hz`，`W = 5 s` | `R = 0`，`B = 250,000,000`，`sequenceEnd = 275,000,000`；单路 CLK/Q 各 `55`，STEP/DAQ 各 `5` |
| **A2** | 全改为 `20 Hz`，`W = 5 s` | `R = 0`，`B = 250,000,000`，`sequenceEnd = 262,500,000`；单路 CLK/Q 各 `105`，STEP/DAQ 各 `5` |
| **A3** | `20 Hz`，双激光 CLK 分别设为 `(25 ms, 0)` 与 `(0, 25 ms)` | 两次均 `R = 0`、`B = 250,000,000`（防止只取首个启用通道而非 `min`） |
| **A4** | 仅选 Laser 2，`Ch5/6 = 1 Hz`，`Ch5 delay = 500 ms`，`Ch6 rel = 100 μs`，电机/DAQ `10 Hz`，`N = 10` | `W = 0.1 s` → `R = 25,000,000`、`B = 30,000,000`（对齐增量 0）；`W = 0.100000001 s` → `B = 35,000,000`；两次均通过且正式窗口含完整脉冲 |
| **A5** | A4 改 `N = 5`，`W = 0.1 s` | `sequenceEnd = 1.1 s`，下次 CLK 在 `1.5 s`，正式窗口无完整脉冲，必须拒绝 |
| **A6** | `10 Hz`，`N = 5`，`P = 2`，`W = 5 s` | 正式窗口 `3` 周期；STEP `5`、DAQ `3`、单路 CLK/Q 各 `53` |
| **A7** | `10 Hz`，`W = 100 s`，再切 `N = 0` | `B = 5,000,000,000`，`Ch0/7` 延迟 `5,000,005,000`（高 32 位均为 `1`）；连续模式计数为 `0`，越过预览截止仍运行 |
| **A8（旧异频用例迁移）** | 保留原 `heated()` + `laser2=true`、`Ch5/6 = 1 Hz`、`Ch5 delay = 0`、`Ch6 delay = 500 ms`、`W = 0.1 s` | `R = 0`、`B = 5,000,000`；`N = 5` 与 `N = 10`（`sequenceEnd = 1.1 s`，Ch5 第 2 沿在 `1.0 s` 但配对 Ch6 在 `1.5 s` 跨截止，故 Ch5 `count = 1` 落在 `0 < B`）均拒绝；**`N = 15`**（`sequenceEnd = 1.6 s`）时 `W = 0.1 s`（`B = 5,000,000`）与 `W = 0.100000001 s`（`B = 10,000,000`）均通过 |

同时继续覆盖：关闭预热、仅激光、无电机且 DAQ 开启（`v6.8` 允许 / `v6.7` 拦截）、禁用通道有更早延迟不参与 `min`、运行总长与计数溢出。

#### B. C1 / P1-1 / P1-4 / P2-6 核心单测
1. **端口规范化与合并（C1）**：
   - `normalizeComPort`：`" com7 "` → `"COM7"`，`"COM12"` → `"COM12"`；拒绝 `""`、`"COM0"`、`"COM07"`、`"COM7-备用"`、`"COM7 · CH340"`、`"LPT1"`；
   - `mergeSerialPorts`：验证中文设备描述 UTF-8 保留、SetupAPI 与 SERIALCOMM 重复合并保留描述、数字排序（`COM3 < COM4 < COM12`）、空输入集合、忽略非法端口名；
   - 调用实机 `enumerateSerialPorts()` 不崩溃，若 `ok == true` 则所有结果均合法且有序无重复。
2. **原子 `revision_` 与并发一致性（P1-1）**：
   - 并发读线程持续断言 `before <= snap.revision <= after` 单调性；
   - 受控静默态断言 `currentRevision() == snapshot().revision`；覆盖状态跃迁、仅蜂鸣器消息变化、无预热运行、快速 `STOP`。
3. **计划摘要生命周期（P1-4）**：
   - 门控拒绝（`v6.7` 无电机）不覆盖旧轮摘要；
   - `Starting` 中断（延迟 `0x21`/`0x25`/`0x22` 后立即 `STOP`）、拒帧、ACK 超时、重连与 `takeover` 均不发布 `hasPlanSummary`；
   - `START` 确认后立即发布正确 `plannedActive`/`plannedCounts`/`plannedFinite`/`plannedSequenceEnd`，并在 `DONE` 与正常中途 `STOP` 后保留。
4. **超时缓存状态机（P2-6）**：
   - 注入模拟 setter 断言调用序列：open→20、重复 20（零调用）、尾段 7（调 7）、重复 7（零调用）、下次恢复 20（调 20）、close+reopen（调 20）、setter 失败时缓存保持旧值并抛异常。

### 3.2 `tests/UiSelfTest.cpp` 必测用例
1. **串口下拉与热插拔（C1）**：
   - 注入可控 `PortEnumerator`：启动静默加载；模拟插拔新增 `COM9` 后在 `250 ms` 内先展开下拉再等防抖到期，断言下拉立即含 `COM9` 且事件日志**恰好出现 1 条**新增记录；
   - 测试空列表→多项、已选口拔出、列表重排、光标与选区还原：均不改选、不置脏、不重编译；
   - 模拟枚举失败 (`ok=false`)：保留旧列表，不误报批量拔出；
   - 手输 `"COM7-备用"` / `"COM07"` 校验失败且禁止连接与未连接态直接 STOP；选中带描述项后编辑框变为纯 `"COM7"`；
   - 更新旧断言：精确验证窗口内仅存在唯一的 `portCombo` (`QComboBox`)。
2. **双错误隔离、保视口与非 `fast` 防抖（P1-2）**：
   - 放大 `TimingChart` 后改串口名、清空串口再恢复、点击无改动“离线检查”：有效视口均不被重置；
   - 存在时序错误时改串口：清空串口错误不清除时序错误；
   - 新建非 `fast` 实例（`fast = false` + `SimulatedPaf8Firmware` + 临时配置）：快速连续编辑合并预览，立即点击“离线检查”/“开始运行”同步生效且等待 `> 150 ms` 后不被旧值覆盖；开关与方向仍即时响应；保存失败与待确认 v1 迁移仍阻断启动。
3. **空闲快照零开销与运行阶段刷新（P1-1）**：
   - 分别统计 `snapshotCalls_` 与 `phaseRefreshCalls_`：空闲静默 200 ms 内 `snapshotCalls_` 增量为 `0`；无预热正式运行与预热运行期间 `phaseRefreshCalls_` 随时间推进更新且 `snapshotCalls_` 仅随控制器发布增长。
4. **密集绘图像素一致性与耗时统计（P1-3）**：
   - 固定尺寸离屏渲染，验证高有效、低有效、孤立窄脉冲、列边界、末脉冲后空白、分组间隙（`P > 1`）与原逻辑等价；在日志打印全密集与交替跳变模式的耗时与 `lastPaintStats()`。
5. **报错自动滚入视口 + 4 列计划计数与正式运行计时（P1-4）**：
   - `1060×660` 下滚至错误区不可见，触发离线检查/启动失败后断言 `motor->error` 位于 `paramScroll_->viewport()->rect()` 可视区；普通键入不改变滚动条位置；
   - 断言 `statusTable` 为 4 列，第 5 行对应 Ch7；有限运行显示含预热的计划数（含 A2 短计划 `0.25 s` 精度验证）、连续运行显示 `连续 (∞)`、接管模式显示 `—` 且不推算本地时间。
6. **游标读数与快捷跳转（P2-5）**：
   - 测试 `baseCycleTicks = 2,500,000,000`（`50 s`）时 `jumpWarmupBoundary()` 跨度 `5,000,000,000` 无 32 位溢出；
   - 覆盖连续模式靠近 `INT64_MAX`、鼠标移出 `plotRect()` 但仍在控件内、拖动、`plan_ == nullopt`、`B == 0` 禁用右键边界项，以及 `span_ < 5000` 时读数含 `ticks`。
7. **动态 Tooltip（P2-7）**：
   - 验证 `Ch3 = 0.01 μs`、`Ch4 = 0.01 μs` 时 Q 延迟 Tooltip 显示 `1 ticks`（先相加后取整）；修改 Ch3 延迟后 Ch4 Tooltip 联动更新；非法值提示正常；`P > 1` 时电机频率 Tooltip 同时区分基准周期与 STEP 间隔。

---

## 4. 待实机核验清单（执行代理仅记录，不可伪造通过）

1. **串口热插拔实测（C1）**：实机插拔 FPGA 控制板 USB 串口线，确认下拉列表实时刷新、日志精准播报新增/拔出 `COMx` 与芯片友好名、运行中拔线仍保持原端口锁定并可通过恢复原口停止。
2. **示波器波形实测（C2）**：
   - **A2 样例**（`20 Hz, W=5 s, CLK=0, STEP/DAQ delay=100 μs`）：以首 CLK 有效沿触发示波器，首 STEP 与 DAQ 均应相对该沿延迟 **`5.000100 s`**（`250,005,000 ticks`），`B = 5.000000 s` 为正式窗口边界；
   - **A4 样例**（仅 Laser 2，`1 Hz CLK=500 ms`，`10 Hz STEP/DAQ delay=100 μs`，`W=0.1 s`）：首 STEP 与 DAQ 相对首 CLK 延迟 **`0.100100 s`**，相对 START 延迟 **`0.600100 s`**（注意 `FpgaController` 提前触发保护含 `0.5 s` 容差，短预热必须以示波器实测为准）；
   - 记录示波器通道、极性、时基精度与实测偏差（主机 ACK 时刻不能替代硬件零点）。
3. **版本与发布决策**：以上离线回归与实机确认完成后，由用户决定最终版本号（`v1.0.1` 或 `v1.1.0`）、文档定版、打标签与远端推送。
