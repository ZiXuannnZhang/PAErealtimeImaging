# Changelog — PAEIICM

本文件采用 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/) 风格，版本号遵循语义化版本（SemVer `MAJOR.MINOR.PATCH`）。Git 标签统一使用 `paeiicm/vX.Y.Z` 前缀。

## [1.1.0] - 2026-12-20

功能与交互增强版本（分支 `control/paeiicm`，标签 `paeiicm/v1.1.0`，零下位机 `PAF8 v6.8` 固件改动）。

### Added
- **串口下拉列表与热插拔实时识别（C1）**：
  - `paf8_core` 新增纯 Win32 宽字符 UTF-8 串口枚举（`SetupDi` + `SERIALCOMM` 去重、数字升序，仅链接系统自带 `setupapi`/`advapi32`，不引入 `Qt6SerialPort.dll`）及严格整串 COM 校验 `normalizeComPort()`；
  - 前端新增可编辑 `PortComboBox`（下拉展示 `COMx · 设备友好名`，选中读 `UserRole` 规范为纯 `COMx`），支持点开下拉即时刷新与 `WM_DEVICECHANGE` `250 ms` 防抖热插拔日志差集播报，不擅自覆盖用户已选端口。
- **运行状态计划对照与正式运行计时（P1-4）**：
  - `FpgaController` 仅在 `START (0x22)` ACK 确认进入 `Running` 的同一次发布中写入本次运行计划摘要（门控拒绝、启动中断/拒帧/超时、重连与接管均不发布本地计划）；
  - `RunStatusPage` 状态表扩展至 4 列（`输出通道 / 引脚 / 实测计数 / 计划计数`），正式运行阶段按正式窗口 `(elapsed - B/F) / ((sequenceEnd - B)/F)` 实时显示耗时与预计时长（`< 10 s` 短计划精确至 2 位小数）。
- **时序预览游标读数、右键快捷定位与表格动态提示（P2-5 / P2-7）**：
  - `TimingChart` 新增鼠标悬停时间标尺与读数胶囊（窗口 `< 100 μs` 追加精确 `ticks`）以及绘图区右键菜单（`恢复全览` / `跳转首周期` / `跳转预热边界 B`，64 位防溢出）；
  - `ChannelTable` 频率、脉宽与延迟输入框新增动态 Tooltip（按编译器先相加后取整规则显示 Q 绝对首沿，并区分 `P > 1` 时的电机基准周期与 STEP 间隔）。

### Changed
- **激光预热起点改为最早首路激光外触发 CLK（C2）**：
  - `Paf8Protocol::compile()` 将预热基准点 `R` 由最晚首 Q 沿改为已启用激光器最早的首个外触发 CLK 沿（`min(a[3].delay, a[5].delay)`），消除默认 `Q delay = 100 μs` 导致的整秒预热向上进位（如 `5 s -> 5.05 s / 5.10 s`）；摘要栏按整数 ticks 精确分离首 CLK、实际等待与正式窗口起点 `B`。
- **前后端效率与交互优化（P1-1 / P1-2 / P1-3 / P1-4 / P2-6）**：
  - `FpgaController` 统一持锁发布原子 `revision_`，`MainWindow::refresh()` 空闲态零锁零深拷贝快路径，运行态 `100 ms` 节流刷新阶段显示；
  - 串口错误与时序错误独立维护，改串口不重编译、不重置 `TimingChart` 有效视口；同计划 `setPlan()` 保留视口；非 `fast` 模式表单文本编辑 `100 ms` 防抖（离线检查/启动立即同步提交）；
  - `TimingChart` 密集脉冲改用连续跳变区间合并 `fillRect` + 批量 `drawLines`（逐像素等价，绘制调用数由数百次降至个位/数十次）；
  - 离线检查与启动报错自动滚动至 `motor->error` 可见区；
  - `Win32SerialTransport::exchange()` 仅在 `SetCommTimeouts` 成功后缓存当前读超时，消除健康轮询重复系统调用。

### Verified
- 双壳离线回归（PowerShell 5.1 `cmd /c build.cmd -Test` 与 PowerShell 7 `pwsh -NoProfile -File .\tools\build.ps1 -Test`）全部零警告退出码 0，覆盖 A1–A8 预热矩阵、串口枚举与热插拔、非 `fast` 防抖、密集绘图像素等价及 `paf8_core` 零 Qt 符号核查；
- 候选实测包 `PAEIICM_v_1_0_0.exe`（`63e63dc`，SHA-256 `84FF05BB13820FA9C082A585FE3DD9178694C4722DC602C5AEA335C013DC7A6D`）已由用户完成采集卡联动与示波器波形实测，未发现阻塞点（物理电机与两台物理激光器待带载挂载复核）。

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
