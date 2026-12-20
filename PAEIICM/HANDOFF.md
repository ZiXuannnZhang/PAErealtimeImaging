# HANDOFF — PAEIICM 当前接力入口

> 更新时间：2026-12-20（UTC+8）。模块独立分支：`control/paeiicm`；当前版本：`v1.0.0`（标签 `paeiicm/v1.0.0`）。

本文件用于新电脑或新代理会话在几分钟内接手 `PAEIICM` 控制模块。完整状态见 [PROJECT_STATUS.md](PROJECT_STATUS.md)，构建与版本规则见 [BUILD_STANDARD.md](BUILD_STANDARD.md)。

## 1. 新机器克隆与检出（必看）

仓库历史目录 `CODEX_REPORTS/` 含超过 Windows 260 字符限制的文件路径，克隆时**必须**开启 `core.longpaths=true`：

```powershell
git -c core.longpaths=true clone --branch control/paeiicm https://github.com/ZiXuannnZhang/PAErealtimeImaging.git PAErealtimeImaging
Set-Location PAErealtimeImaging
git config --local core.longpaths true
```

如已有本地仓库，切换至控制模块分支：

```powershell
git fetch --prune origin
git switch control/paeiicm
git merge --ff-only origin/control/paeiicm
```

## 2. 阅读顺序

1. [PROJECT_STATUS.md](PROJECT_STATUS.md) — 验证现状、冻结语义与待挂载硬件项；
2. [BUILD_STANDARD.md](BUILD_STANDARD.md) — 工具链路径、单源版本号规则、`build.cmd -Test` 与固件流程；
3. [README.md](README.md) — 目录架构、配置文件路径与兼容矩阵；
4. [CHANGELOG.md](CHANGELOG.md) — `v1.0.0` 及后续版本演进；
5. 需要追溯重构细节或设计理由时，查阅 [docs/README.md](docs/README.md) 下的历史档案。

## 3. 快速验证环境与构建

```powershell
Set-Location <repo>\PAEIICM
cmd /c build.cmd -Test
```

通过标准：
- `check_firmware.ps1` 输出 `F08 static PASS` 与 `E10 static PASS`；
- `paf8_core_tests.exe` 退出码 `0`；
- `PAEIICM_v_1_0_0.exe --version` 输出 `PAEIICM v1.0.0 (...)`；
- `PAEIICM_v_1_0_0.exe --test-ui` 输出 `T01..T10 PASS` 且退出码 `0`。

## 4. 硬性工作边界

- **目录隔离**：在启动与采集端合并任务之前，所有源码、脚本、文档、`.gitignore` 维护**严格限制在 `PAEIICM/` 目录内**，不要修改仓库根目录文件或 `MC_410T_MultiCard/`。
- **核心纯洁性**：`PAEIICM/core/`（`paf8_core`）必须保持零 Qt 依赖、零文件 I/O，确保未来可直接嵌入 `PAimageReceiverDiagnostics`。
- **配置文件隔离**：默认使用 `%LOCALAPPDATA%\PAEIICM\config.json`（首次缺失时只读拷贝 `%LOCALAPPDATA%\PAimage_FPGA_Minimal\config.json`），严禁触碰旧联合程序 `PAimage_FPGA\fpga_axes_v7.ini`；测试与截图必须传 `--config` 沙盒路径。
- **交付版本一致性**：发版前务必在最终待交付 commit 上重新运行 configure/build，保证窗口标题与 `--version` 中的 7 位 Git SHA 精确对应且不带 `-dirty`。
- **实机边界**：不可用离线模拟测试替代实机硬件验证；物理电机与两台物理激光器接入前，文档中须如实保持“待带载复核”状态。

## 5. 硬件与固件速查

- **FPGA 平台**：Zynq-7010 (`XC7Z010CLG400-1`)，V3.9 底板，50 MHz（`20 ns/tick`），串口协议 `PAF8 v6.8`（兼容 `v6.7` 带电机模式）。
- **引脚驱动**：`pulse_out[0..7]` 与 `motor_dir[0..2]` 已在 `firmware_v6_8/constraints/paf8_top.xdc` 中设为 `DRIVE 16`、`SLEW SLOW`。
- **蜂鸣器**：板载 `M14` 为高有效有源蜂鸣器（不可调音量），通过 `30 ms` 脉宽与 `0x27` 仅报警模式控制。
- **采集联调网卡坑点**：外接 Realtek USB 10GbE 网卡若启用节能会导致启动前几秒丢包，配置清单见 [NIC_TUNING_GUIDE.md](NIC_TUNING_GUIDE.md)。
