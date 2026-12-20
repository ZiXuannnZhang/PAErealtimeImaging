# PAEIICM 构建、版本与交付规范

> 更新时间：2026-12-20（UTC+8）。本规范仅作用于 `PAEIICM/` 模块，并刻意与采集端 `PAERealtimeImaging/BUILD_STANDARD.md` 保持同一套 Windows 工具链标准。

## 1. 标准 Windows 工具链

与主采集程序完全一致，避免跨模块环境割裂：

```text
Qt           : Qt 6.8.0
Qt kit       : mingw_64
MinGW        : Qt Tools/mingw1310_64
Ninja        : Qt Tools/Ninja
CMake        : Qt Tools/CMake_64
C++ standard : C++17 (-Wall -Wextra -Werror)
```

默认安装路径（由 `tools/build.ps1` 使用）：

```text
D:\Qt\Qt6.8.0\6.8.0\mingw_64
D:\Qt\Qt6.8.0\Tools\mingw1310_64
D:\Qt\Qt6.8.0\Tools\Ninja
D:\Qt\Qt6.8.0\Tools\CMake_64
```

如换机后 Qt 路径不同，请先确认路径并记录，切勿无记录覆盖脚本默认路径。

## 2. 单一真相源版本管理（SemVer + BuildIdentity）

1. **版本定义唯一入口**：`PAEIICM/CMakeLists.txt` 中的：
   ```cmake
   project(PAEIICM VERSION 1.1.0 LANGUAGES CXX)
   ```
2. **自动派生项**（禁止在别处手工硬编码版本号）：
   - 可执行文件名：`PAEIICM_v_<MAJOR>_<MINOR>_<PATCH>.exe`（当前为 `PAEIICM_v_1_1_0.exe`）；
   - Windows 资源版本：`build/release/generated/app.rc`（由 `resources/app.rc.in` 渲染 `FILEVERSION` / `PRODUCTVERSION` / `OriginalFilename`）；
   - 运行时版本头：`build/release/generated/VersionInfo.h`（由 `ui/VersionInfo.h.in` 渲染 `PAEIICM_VERSION_STRING`、`PAEIICM_GIT_SHA`、`PAEIICM_TRACKED_DIRTY`、`PAEIICM_FIRMWARE_TARGET`）；
   - 主窗口标题：`PAEIICM v<X.Y.Z> (<7位SHA>[-dirty]) · 光声内窥控制模块`；
   - 命令行查询：`--version` 输出 `PAEIICM v<X.Y.Z> (git=<7位SHA>[-dirty], firmware=PAF8 v6.8, exe=PAEIICM_v_X_Y_Z.exe)`。
3. **升级版本步骤**：
   - 修改 `PAEIICM/CMakeLists.txt` 的 `VERSION`；
   - 更新 `PAEIICM/CHANGELOG.md` 与 `PAEIICM/PROJECT_STATUS.md`；
   - 提交最终 commit 后**重新执行 `cmd /c build.cmd -Test`**，确认无 `-dirty` 标记；
   - 打附注标签：`git tag -a paeiicm/vX.Y.Z -m "PAEIICM vX.Y.Z"`。
4. **独立版本域（不随上位机版本号联动）**：
   - `config.json` 的 `schemaVersion`（当前 `2`）：仅在配置格式不兼容变更时递增；
   - 固件协议能力版本（当前 `PAF8 v6.8`）：仅在 FPGA 协议或行为变化时更新。

## 3. 标准构建与离线回归

在 `PAEIICM/` 目录下执行：

```powershell
# PowerShell 5.1 / cmd 标准入口
cmd /c build.cmd -Test

# 或 PowerShell 7 直接调用
pwsh -NoProfile -File .\tools\build.ps1 -Test
```

`build.ps1` 自动执行以下流程：
1. 解析 `CMakeLists.txt` 中的 `VERSION`，推导出预期可执行文件名；
2. 使用 Ninja 配置并构建 `Release`（`build/release`）；
3. 部署所需 Qt 6 / MinGW 运行时 DLL 及 `qwindows.dll`、`qoffscreen.dll`、`qico.dll` 至 `bin/`（不依赖 `Qt6SerialPort.dll`，串口枚举仅使用系统 `setupapi` / `advapi32`；若 `bin/` 中残留旧版本 `PAEIICM_v_*.exe` 会打印警告）；
4. `-Test` 模式下依次运行：
   - `tools/check_firmware.ps1`（固件源码与 FSBL 静态校验）；
   - `build/release/paf8_core_tests.exe`（核心单测）；
   - `bin/PAEIICM_v_X_Y_Z.exe --version`（版本身份自检）；
   - `bin/PAEIICM_v_X_Y_Z.exe --test-ui`（离屏 UI 全链路回归，使用隔离临时目录与只读 ACL 测试，不触碰用户真实配置）。

## 4. 最终交付构建判定标准

正式交付或实机测试前必须全部满足：
1. 工作区 `git status --porcelain --untracked-files=no` 为空（tracked-clean）；
2. 在最终目标 commit 上重新执行过 `cmd /c build.cmd -Test`；
3. `--version` 输出的 7 位 SHA 与 `git rev-parse --short=7 HEAD` 一致且不含 `-dirty`；
4. 记录交付可执行文件的字节数与 SHA-256，以及对应 `bin/` 完整目录（不单独拷贝裸 exe）。

## 5. 下位机 `PAF8 v6.8` 固件构建与烧录

固件源码位于 `PAEIICM/firmware_v6_8/`，依赖外部装有 Vivado 2020.2 + `bootgen` 的 Windows 机器：
- 详细命令与核查清单见 [firmware_v6_8/BUILD_AND_FLASH.md](firmware_v6_8/BUILD_AND_FLASH.md)；
- 打包传输给 Vivado 机器：`.\firmware_v6_8\scripts\package.ps1`（生成物落在 `firmware_v6_8/build/`，已被 `.gitignore` 忽略，不入库）。
