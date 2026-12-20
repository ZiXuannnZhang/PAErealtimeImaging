# PAimage_FPGA 验证回执（V1–V6）

> **执行时间**：2026-12-19 11:26
> **工作区**：`D:\Antigravity\PAEFPGAMODULE`
> **对应清单**：`fpga_control\VERIFICATION_CHECKLIST.md`（“一、交给新会话执行的验证任务（V1–V6）”）
> **结论**：V1–V4 全部 **PASS**（退出码均为 `0`）；**V5** 改用 `Start-Process -Wait` 后生成全部 PNG 且退出码均为 `0`，但人工抽查截图发现 **2 处真实 UI 渲染截断/重叠问题**，且清单 V5 示例命令有 **2 处缺陷**，记为 **FAIL**；**V6** 完成文档逐行复核，记录多处偏差（未改动任何源码或既有文档）。

---

## 一、硬约束核验

| 约束项 | 核验结果 | 证据 |
| --- | --- | --- |
| 不修改任何源码文件 | 已遵守 | 仅执行验证、只读比对并新增本回执文件；未修改 `src/`、`tests/`、`fpga_control/src/`、`HANDOFF.md`、`README.md` 或 `VERIFICATION_CHECKLIST.md` |
| 不触碰原件 `Z:\scz\正点原子\上位机` | 已遵守 | `verify_original.py` 实测 `missing: 0  added: 0  size/mtime changed: 0`、`107 of 107 sources hashed again, 0 differ or are missing`，末行 `ORIGINAL UNTOUCHED` |
| 不触碰旧副本 `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` | 已遵守 | 全程未访问该目录 |
| 不修改真实参数文件 `C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini` | 已遵守 | V4/V5 前后核对完全一致：`Length=1578`、`LastWriteTimeUtc=2026-12-18 14:09:16`（本地 `22:09:16`）、SHA-256 为 `931BCFFFA9CCE38F78F6C1C62318E57B170F0D954D1FB0AF91B501195D96A0C4` |

---

## 二、验证总表

| 项目 | 结果（PASS / FAIL / SKIP） | 退出码 | 关键实测输出 / 证据 |
| --- | --- | --- | --- |
| V1 `build.cmd -Test` | **PASS** | `0` | 引擎自检：`FPGA engine self-test: PASS 2275 checks`；界面层自检：`Qt front-end self-test: PASS 271 checks`。**未走目录联接**（日志无 `Building through the junction`，直接构建于 `D:/Antigravity/PAEFPGAMODULE/fpga_control/build`）。部署目录 `fpga_control\bin\` 共 **20** 个文件、合计 **33,846,807** 字节；新 `PAimage_FPGA.exe` 为 **1,360,351** 字节（`2026/12/19 11:19:24`），Qt 运行库均提示 `is up to date`。 |
| V2 `run_harness.cmd` | **PASS** | `0` | `BUILD msvc release = 0`、`BUILD msvc debug = 0`、`BUILD mingw release = 0`、`BUILD mingw debug = 0`；4 项 `RUN` 返回码均为 `0`，均输出 `PASS 2275 checks`；末行 `REGRESSION PASSED`。告警统计：MSVC Release `2` 条、Debug `2` 条（均 `C4244`）；MinGW Release `43` 条、Debug `43` 条（两套合计 `86` 条）。 |
| V3 `verify_original.py` | **PASS** | `0` | `original: 131 files now, 131 in the record made before the work`；`missing: 0  added: 0  size/mtime changed: 0`；`107 of 107 sources hashed again, 0 differ or are missing`；`working copy: 104 files identical to the original`；`modified: ['src/fpga_control.cpp', 'src/fpga_control.h', 'src/fpga_help.inl']`；`added: ['src/fpga_frontends.inl']`；末行 `ORIGINAL UNTOUCHED`。 |
| V4 `real_run.ps1` | **PASS** | `0` | 执行前已确认无正在运行的 `PAimage_FPGA.exe`。实测输出：`running: pid 36996`；`window title: FPGA Control 1.14.25 · 激光基准`；`responding: True`；`closed: True, exit code: 0`；`parameter file unchanged: True`。 |
| V5 离屏截图检查 | **FAIL** | `0` / `0`（改用 `Start-Process -Wait` 后） | 按清单原命令 `& ...` 直接调用 `WIN32` GUI 程序不会等待退出，首轮得到 `demo exit=, real exit=, png count=0`。改用 `Start-Process -PassThru -Wait` 后：`demo exit=0`、`real exit=0`，生成 **18** 张 PNG（`demo_01_channels.png` 尺寸 `3000x1800`）。因 `real` 副本名为 `fpga_axes_v7_copy.ini` 未被引擎识别，另建子目录保留原文件名 `fpga_axes_v7.ini` 重截 `real_named_*.png` **9** 张（`exit=0`）。**观感**：`channels`、`status_idle`、`parameters_1`、`parameters_2`、`status_running`、`channels_running`、`status_done` 及左栏 400 px 无截断/错列；**但 `timing_overview` 与 `timing_detail`（demo 与 real 均有）存在 2 处真实渲染问题**（见第三节）。 |
| V6 文档一致性复核 | **PASS**（复核完成，有偏差） | — | 验证数字 `2275 / 271`、`ORIGINAL UNTOUCHED`、4 改动文件、CLI 参数及退出码（`0/1/2/3/4`）、截图命名与 `3000×1800` 尺寸、色表十六进制、`finalReturnSelection` 顺序（`{1u, 0u, 2u}`）、`closeStandalonePanel()` 行号（`src\fpga_panel.inl:635`）、`setWindowTitle` 行号（`fpga_control\src\MainWindow.cpp:66`）及 `tools\verify\` 文件清单与源码一致。**发现的偏差详见第四节**。 |

---

## 三、异常日志与需主会话跟进的问题

### 1. V5 实测发现的 2 处真实 UI 渲染问题（源码未改）

- **`TimingChart` 左侧行副标题纵向错位并被裁切**
  - 位置：`fpga_control\src\TimingChart.cpp:317-322`
  - 现象：第一行使用高度 `rowH / 2 + 3`，第二行使用 `QRect(9, y + rowH / 2 - 1, kLabelWidth - 10, rowH)`（高度误传 `rowH` 而非 `rowH / 2`），导致 `J3-17 · 高有效`、`J3-19 · 低` 等副标题压在行底分割线上并逼近/贴合下一行标题。
  - 证据：`demo_02_timing_overview.png`、`demo_03_timing_detail.png`、`real_named_02_timing_overview.png`、`real_named_05_parameters_1.png` 中，`电机3 DIR` 行的 `J3-7 · 低` 均被下方高亮行（`激光1 外触发`）裁去下半截。
- **`rangeSpan`（`窗口 μs`）输入框过窄，科学计数法左端被裁切**
  - 位置：`fpga_control\src\MainWindow.cpp:311`（固定宽度 `96`）
  - 证据：`demo_02_timing_overview.png` 中 `1.161918e+08` 显示为 `161918e+08`；`real_named_02_timing_overview.png` 中 `2.16027e+08` 显示为 `.16027e+08`。

### 2. V5 清单示例命令本身的 2 处问题

- `fpga_control\VERIFICATION_CHECKLIST.md:102-105`：在 PowerShell 中直接 `& "...\PAimage_FPGA.exe" --screenshot ...` 调用 `WIN32` 子系统程序不会等待退出且 `$LASTEXITCODE` 为空，应改用 `Start-Process -PassThru -Wait -WorkingDirectory $shotDir`。
- `fpga_control\VERIFICATION_CHECKLIST.md:99-100`：示例将副本命名为 `fpga_axes_v7_copy.ini`，而 `fpga_control\src\main.cpp:118` 的 `seedSandbox()` 保留原文件名拷入沙箱，导致引擎无法识别并回退到空默认值（`COM3`、全部通道关闭、报错 `同步扫描必须启用扫描电机。`）。应放在独立子目录并保持文件名 `fpga_axes_v7.ini`；`fpga_control\HANDOFF.md:515` 也未注明此单文件命名约束。

---

## 四、V6 文档一致性偏差清单

### 1. `fpga_control\HANDOFF.md`

- **仍指向旧副本 `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` / `上位机_副本` 的行（共 12 行）**
  - L50、L51、L140、L155、L572、L575、L578、L581、L582、L691、L753、L754
  - 另含历史临时目录 `%TEMP%\pa_fpga_work\` 引用：L230、L549、L558、L646、L723
- **L427、L434（§14.1 `objectName` 错误）**
  - 文档称 94 号“锁定周期至最高 Q”复选框的 `objectName` 为专门名字 `lockToggle`；源码 `fpga_control\src\ParameterForm.cpp:408-409` 通过 `addCheckBox(..., help::kLockToQ)` 创建，实际 `objectName` 为 `check94`（`lockToggle()` 仅为 C++ 成员函数名）。
- **L437-441（§14.2 漏列 6 个字面量 `objectName`）**
  - 源码中存在但文档未列出：`mainWindow`（`MainWindow.cpp:64`）、`controlPanel`（`MainWindow.cpp:105`）、`log`（`MainWindow.cpp:173`）、`statusBox`（`MainWindow.cpp:207`）、`statusBar`（`MainWindow.cpp:214`）、`timingChart`（`TimingChart.cpp:103`）。
- **L377-378（§13.3 漏列 1 个测试文件）**
  - 列出了 15 个 `tests\fpga_*_tests.inl`，漏了在 `src\fpga_control.cpp:781` 被 `#include` 的 `fpga_async_stop_tests.inl`。
- **L346（§13.1 修改行数表述略偏）**
  - 写 `fpga_control.cpp`“改了 6 行”；与原件只读 diff 核对为 **新增 4 行 + 修改 1 行（共 5 处，797 → 801 行）**。其余 3 个文件准确：`fpga_control.h` 155 → 183 行、`fpga_help.inl` 200 → 203 行、`fpga_frontends.inl` 26 行。
- **L386（§13.4 行数偏差）**
  - `build.cmd` 写 `2` 行，实际为 **10** 行；L51 与 L381 写“Qt 界面约 5000 行”，实际 `fpga_control\src\` 20 个文件共 **4,634** 行（`CMakeLists.txt` 82、`build.ps1` 155、`build.cmd` 10、`styles.qss` 185 均准确）。
- **L254（§10.3 告警数口径不清）**
  - 写“MinGW `-Wall -Wextra` 下有 86 条风格类告警”；V2 实测为 MinGW **Release 43 条 + Debug 43 条 = 合计 86 条**，并非单次构建 86 条。
- **已过时的状态描述（V1 执行后）**
  - L238-240（§10.2 #5）：仍称 `build.cmd -Test` 未重跑、`bin\PAimage_FPGA.exe` 仍是 09:10 版本（现为 `2026/12/19 11:19:24` 重建，字节数同为 `1,360,351`）。
  - L746（§20.3）：称 `fpga_control\build\` 目前不存在（V1 后已存在）。
  - L92-94 与 L741：强调保留 `%TEMP%\paimage_fpga_host` 联接（当前纯 ASCII 工作区下 `build.cmd` 未创建/使用联接）。
- **L50 / L565（`bin\` 大小表述）**
  - 写“约 33 MB”；实际 20 个文件共 `33,846,807` 字节（33.85 MB / 32.28 MiB）。
- **L515（§15.4 `--ini` 说明不全）**
  - 未说明传入单个 INI 文件时须保持引擎期望的文件名（`fpga_axes_v7.ini` 或旧版 `fpga_*_v?.ini`）。

### 2. `fpga_control\README.md`

- 无 `上位机_副本` 或 `ZcodeWorkSpace` 旧路径；验证数字 `2275 / 271`、Qt 套件路径、CLI 参数与退出码、4 个引擎改动文件描述均与源码/实测一致。
- L14-28 目录树漏列 `HANDOFF.md`、`VERIFICATION_CHECKLIST.md`（及 V1 生成的 `build\`）。
- L75-81 未说明迁移至纯 ASCII 路径后 `build.cmd` 不再触发目录联接。

---

## 五、原始输出摘要与留存路径

### V1（`build.cmd -Test`，exit `0`）

```text
-- Build files have been written to: D:/Antigravity/PAEFPGAMODULE/fpga_control/build
-- Installing: D:\Antigravity\PAEFPGAMODULE\fpga_control\bin/./PAimage_FPGA.exe
  FPGA engine self-test: PASS 2275 checks
  Qt front-end self-test: PASS 271 checks

PAimage_FPGA is ready in D:\Antigravity\PAEFPGAMODULE\fpga_control\bin
```

### V2（`run_harness.cmd D:\Antigravity\PAEFPGAMODULE\src`，exit `0`）

```text
BUILD msvc release = 0
BUILD msvc debug = 0
BUILD mingw release = 0
BUILD mingw debug = 0
RUN msvc release = 0
PASS 2275 checks
RUN msvc debug = 0
PASS 2275 checks
RUN mingw release = 0
PASS 2275 checks
RUN mingw debug = 0
PASS 2275 checks
REGRESSION PASSED
```

### V3（`verify_original.py`，exit `0`）

```text
original: 131 files now, 131 in the record made before the work
  missing: 0  added: 0  size/mtime changed: 0
original: 107 of 107 sources hashed again, 0 differ or are missing
working copy: 104 files identical to the original
  modified: ['src/fpga_control.cpp', 'src/fpga_control.h', 'src/fpga_help.inl']
  added: ['src/fpga_frontends.inl']
ORIGINAL UNTOUCHED
```

### V4（`real_run.ps1`，exit `0`）

```text
running: pid 36996
window title: FPGA Control 1.14.25 · 激光基准
responding: True
closed: True, exit code: 0
parameter file unchanged: True
```

### V5 截图目录与说明

- 路径：`C:\Users\yyps\AppData\Local\Temp\paimage_fpga_verify_shots\`
  - `demo_01_channels.png` … `demo_09_status_done.png`（9 张，`demo exit=0`，`demo_01_channels.png` 为 `3000x1800`）
  - `real_01_channels.png` … `real_09_status_done.png`（9 张，`real exit=0`，因 `fpga_axes_v7_copy.ini` 未被识别而显示默认值）
  - `real_named_01_channels.png` … `real_named_09_status_done.png`（9 张，`real_named exit=0`，通过 `real_ini\fpga_axes_v7.ini` 正确加载 `COM9` 真实参数副本）
- 其他观察（非故障）：模拟器模式下 `demo_07_status_running.png` / `demo_08_channels_running.png` 左下角状态栏显示 `串口 COM3 · 未连接`（模拟固件未打开真实 `serial` 句柄，符合代码逻辑）。
- 留存目录（均未清理，供主会话复查）：
  - `D:\Antigravity\PAEFPGAMODULE\fpga_control\build\`（V1 生成）
  - `C:\Users\yyps\AppData\Local\Temp\paimage_fpga_verify\`（V2 生成）
  - `C:\Users\yyps\AppData\Local\Temp\paimage_fpga_verify_shots\`（V5 生成）
