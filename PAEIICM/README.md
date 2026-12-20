# PAEIICM — Photoacoustic Endoscopy Instant Imaging Control Module

独立的光声内窥实时成像 FPGA 控制模块（上位机 Qt 6 控制程序 + 下位机 `PAF8 v6.8` 固件源码）。
本目录在 `PAERealtimeImaging` 仓库的长期独立维护分支 `control/paeiicm` 下作为自包含顶层工具存在（参照同级 `PALiveImagingSimSender/`），不改动主采集程序 `MC_410T_MultiCard/` 及仓库根目录文档，待后续整机集成阶段再统一并入 `main`。

## Current status

当前正式发布基线为 **`v1.1.0`**（对应硬件固件 **`PAF8 v6.8`**，标签 **`paeiicm/v1.1.0`**）。
已完成上位机离线构建/自检、`PAF8 v6.8` 与采集程序 `PAimageReceiverDiagnostics.exe` 的采集卡实机联调，以及电机与两台激光器触发波形的示波器验证；物理电机与两台物理激光器待接入实机后复核带载转向与光强稳定时间。详见 [PROJECT_STATUS.md](PROJECT_STATUS.md)。

## Canonical documentation

新会话 / 新代理接手本模块时，按以下顺序读取：

1. [PROJECT_STATUS.md](PROJECT_STATUS.md) — 当前版本、实机/示波器验证边界、冻结语义与下一步计划；
2. [HANDOFF.md](HANDOFF.md) — 跨电脑、跨会话快速接力入口与操作边界；
3. [BUILD_STANDARD.md](BUILD_STANDARD.md) — Windows Qt 6 / MinGW 构建规范、单源版本注入、自检与 Vivado 固件流程；
4. [CHANGELOG.md](CHANGELOG.md) — 语义化版本变更记录（从 `v1.0.0` 起）；
5. [NIC_TUNING_GUIDE.md](NIC_TUNING_GUIDE.md) — 采集端外接 Realtek USB 10GbE 网卡联调调优与启动段丢包排障记录；
6. [firmware_v6_8/BUILD_AND_FLASH.md](firmware_v6_8/BUILD_AND_FLASH.md) — `PAF8 v6.8` 固件仿真、Vivado 2020.2 编译与 SD 卡烧录；
7. [docs/README.md](docs/README.md) — 历史检查点、重构过程文档与离线 UI 截图归档索引。

## Architecture

```text
PAEIICM/
├── core/               纯 C++17 静态库 paf8_core（零 Qt 依赖，可供后续集成进采集端）
│   ├── FpgaConfig.*        单电机 / 独立开关 / 64 位硬件定时预热参数与时序编译
│   ├── Paf8Protocol.*      PAF8 v6.7/v6.8 串口帧编解码（含 0x27 蜂鸣器模式）
│   ├── SerialTransport.*   Win32 串口抽象、宽字符 UTF-8 枚举与离线 SimulatedPaf8Firmware
│   ├── FpgaController.*    7 状态异步控制状态机（原子 revision、START 计划摘要、抢占式 STOP）
│   └── MultiAxisReference.h  #if 0 归档的三轴设计参考
├── ui/                 Qt 6 Widgets 界面层与本地 JSON 持久化
│   ├── main.cpp            入口（--version / --test-ui / --screenshot / --config）
│   ├── MainWindow.*        主窗口（左栏连接/运行/参数/日志，右栏输出通道/时序预览/运行状态）
│   ├── PortComboBox.*      可编辑串口下拉框（展开即时刷新 + WM_DEVICECHANGE 热插拔感知）
│   ├── TimingChart.*       鼠标横向滚轮缩放/左键拖动/双击复位、悬停游标读数与右键快捷跳转
│   ├── RunStatusPage.*     4 列实测/计划计数对照与正式窗口计时
│   ├── ConfigStore.*       %LOCALAPPDATA%\PAEIICM\config.json（支持 v1->v2 迁移）
│   └── VersionInfo.h.in    CMake 注入的 SemVer + Git SHA + Dirty 标识模板
├── tests/              核心单测 paf8_core_tests 与离屏 UI 回归 UiSelfTest
├── resources/          图标、QSS 样式与自动生成的 app.rc.in
├── tools/              build.ps1 / check_firmware.ps1 / 图标与网卡辅助脚本
├── firmware_v6_8/      Zynq-7010 (XC7Z010CLG400-1) PAF8 v6.8 RTL、仿真、约束与打包脚本
└── docs/               二级归档目录（版本演进方案/复核/回执、检查点、v1~v2.4 历史与 UI 截图）
```

## Build & Run

标准 Windows 构建与全量离线回归（工具链与采集端一致：Qt `6.8.0` `mingw_64` + `mingw1310_64` + Ninja + CMake）：

```powershell
Set-Location <repo>\PAEIICM
cmd /c build.cmd -Test
```

构建产物默认部署至 `PAEIICM\bin\`（已被 `PAEIICM/.gitignore` 忽略，不入库）：

```text
PAEIICM\bin\PAEIICM_v_1_1_0.exe
```

常用命令行参数：

```powershell
.\bin\PAEIICM_v_1_1_0.exe --version
.\bin\PAEIICM_v_1_1_0.exe --test-ui --config <path> --log <path>
.\bin\PAEIICM_v_1_1_0.exe --screenshot <prefix>
```

## Configuration & Firmware Compatibility

- **配置文件路径**：`%LOCALAPPDATA%\PAEIICM\config.json`（`schemaVersion: 2`）。首次启动若该文件不存在但存在旧路径 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`，会自动只读复制一份作为初始配置，不修改旧文件；绝不读写旧联合程序 `PAimage_FPGA\fpga_axes_v7.ini`。
- **固件兼容性**：
  - 完整功能（含无电机模式、`16 mA` 驱动、`30 ms` 蜂鸣器与 `0x27` 仅报警模式）需 **`PAF8 v6.8`**；
  - **硬件定时预热**：以 FPGA 接受 START 为零点，取已启用激光器最早的首个外触发 CLK 沿为 R。将 R 加上请求等待时间（向上取整至至少 1 tick）后，向上对齐到基准周期的整数倍，得到正式窗口起点 B。实际等待为 B − R，STEP 和 DAQ 在 B 后按各自延迟输出。双激光首沿错开时，较晚一路等待更短。定时到达不代表实测光强已稳定。
  - 兼容旧 **`PAF8 v6.7`**（带电机运行与 64 位预热），但会在发送 `CONFIG` 前自动拦截无电机模式且不发送 `0x27`。

## Branch & Versioning Policy

- **分支**：`control/paeiicm` 从远端 `origin/main` 分出并作为独立维护线；不改动 `PAEIICM/` 之外的任何仓库文件。
- **版本号**：单一真相源位于 `CMakeLists.txt` 的 `project(PAEIICM VERSION X.Y.Z)`，自动派生可执行文件名 `PAEIICM_v_X_Y_Z.exe`、`app.rc` 资源版本、窗口标题 `PAEIICM vX.Y.Z (<7位SHA>[-dirty])` 与 `--version` 输出。
- **标签**：使用模块前缀标签 `paeiicm/vX.Y.Z`（如 `paeiicm/v1.1.0`），与采集端版本命名隔离。
