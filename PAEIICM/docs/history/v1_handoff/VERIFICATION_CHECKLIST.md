# PAimage_FPGA 续验清单与回执模板

> **工作区根目录**：`D:\Antigravity\PAEFPGAMODULE`
> **Qt 工程目录**：`D:\Antigravity\PAEFPGAMODULE\fpga_control`
> **原件目录（严禁修改）**：`Z:\scz\正点原子\上位机`
> **来源副本（保持只读）**：`D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本`
> **创建日期**：2026-12-19

---

## 一、交给新会话执行的验证任务（本机可执行，不改源码）

> **重要约束**：
> 1. **只执行验证，不修改 `src/`、`tests/`、`fpga_control/src/` 下任何业务源码**（避免改动与用户正在上机实测的第一版程序产生偏差）。
> 2. **严禁触碰原件** `Z:\scz\正点原子\上位机`（连修改时间都不能变），也不要改动旧副本 `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本`。
> 3. **严禁修改用户真实参数文件** `C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini`；离屏截图若需真实参数，必须先拷贝到 `%TEMP%` 再传 `--ini`。
> 4. 若用户正在本机使用 `COM9` 上机实测，**项目 V4（真实启动检查）需避开与用户同时操作或先向用户确认**（`real_run.ps1` 不会主动打开串口，但会短暂弹出程序窗口）。

### V1. 新工作区干净构建 + 部署 + 全量自检（必做，对应 `HANDOFF.md` §10.2 #5）

**目的**：确认上一轮文档/工具更新后、以及迁移到纯 ASCII 路径 `D:\Antigravity\PAEFPGAMODULE` 后，构建、部署与自检全部通过。

**执行命令**：
```cmd
cmd /c "D:\Antigravity\PAEFPGAMODULE\fpga_control\build.cmd -Test"
```

**验收标准**：
- 退出码为 `0`
- 确认纯 ASCII 路径下**未触发**中文路径目录联接（日志中不出现 `Building through the junction`）
- 自检输出同时包含：
  - 引擎自检：`PASS 2275 checks`
  - 界面层自检：`PASS 271 checks`
- 部署目录 `D:\Antigravity\PAEFPGAMODULE\fpga_control\bin\` 生成最新 `PAimage_FPGA.exe` 与 Qt 运行库

---

### V2. 引擎四工具链回归（必做，对应 `HANDOFF.md` §17 命令 2）

**目的**：确认共享引擎 `D:\Antigravity\PAEFPGAMODULE\src\fpga_control.cpp` 在 MSVC/MinGW × Release/Debug 四种组合下全部编译并通过 2275 项自检。

**执行命令**：
```cmd
cmd /c "D:\Antigravity\PAEFPGAMODULE\fpga_control\tools\verify\run_harness.cmd D:\Antigravity\PAEFPGAMODULE\src"
```

**验收标准**：
- 4 项 `BUILD` 返回码均为 `0`（MSVC Release/Debug、MinGW Release/Debug）
- 4 项 `RUN` 返回码均为 `0`，报告均为 `PASS 2275 checks`
- 末行输出 `REGRESSION PASSED`，总退出码为 `0`

---

### V3. 原件只读完整性与工作区差异核验（必做，对应 `HANDOFF.md` §17 命令 3）

**目的**：核对原件 `Z:\scz\正点原子\上位机` 131 个文件清单及 107 个源码 SHA-256 与开工前存证完全一致，同时核对本工作区 `D:\Antigravity\PAEFPGAMODULE` 相对原件的改动范围。

**执行命令**：
```cmd
python -I "D:\Antigravity\PAEFPGAMODULE\fpga_control\tools\verify\verify_original.py"
```

**验收标准**：
- 末行输出 `ORIGINAL UNTOUCHED`，退出码为 `0`
- `missing: 0`、`added: 0`、`size/mtime changed: 0`、`0 differ or are missing`
- 本工作区差异仅为：
  - `modified`: `['src/fpga_control.cpp', 'src/fpga_control.h', 'src/fpga_help.inl']`
  - `added`: `['src/fpga_frontends.inl']`
  - 其余 104 个文件与原件完全一致

---

### V4. 真实启动与干净退出验证（必做，对应 `HANDOFF.md` §17 命令 4）

**目的**：验证新工作区部署的 `PAimage_FPGA.exe` 可真实拉起 GUI、正常响应并干净关闭，且不改动用户真实参数文件。

**执行命令**：
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "D:\Antigravity\PAEFPGAMODULE\fpga_control\tools\verify\real_run.ps1" -Exe "D:\Antigravity\PAEFPGAMODULE\fpga_control\bin\PAimage_FPGA.exe" -Ini "C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini"
```

**验收标准**：
- `window title: FPGA Control 1.14.25 · 激光基准`
- `responding: True`
- `closed: True, exit code: 0`
- `parameter file unchanged: True`
- 脚本退出码为 `0`

---

### V5. 离屏截图回归检查（推荐，不改源码）

**目的**：验证 V1 重建后的 `PAimage_FPGA.exe` 离屏截图正常输出且界面无截断/错列。

**执行命令**（在 `%TEMP%\paimage_fpga_verify_shots` 中执行，勿落在 `bin\`）：
```powershell
$shotDir = Join-Path $env:TEMP "paimage_fpga_verify_shots"
New-Item -ItemType Directory -Path $shotDir -Force | Out-Null
$iniCopy = Join-Path $shotDir "fpga_axes_v7_copy.ini"
Copy-Item "C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini" $iniCopy -Force
Push-Location $shotDir
& "D:\Antigravity\PAEFPGAMODULE\fpga_control\bin\PAimage_FPGA.exe" --screenshot demo
$ec1 = $LASTEXITCODE
& "D:\Antigravity\PAEFPGAMODULE\fpga_control\bin\PAimage_FPGA.exe" --screenshot real --ini $iniCopy
$ec2 = $LASTEXITCODE
Pop-Location
"demo exit=$ec1, real exit=$ec2, png count=$((Get-ChildItem $shotDir -Filter '*.png').Count)"
```

**验收标准**：
- 两次调用退出码均为 `0`，共生成 18 张 PNG（`demo` 9 张 + `real` 9 张）
- 抽查关键页（`channels`、`timing_overview`、`parameters_1`、`status_idle`），无文字截断、列错位或控件溢出

---

### V6. 文档逐行一致性复核（对应 `HANDOFF.md` §10.2 #6）

**目的**：通读 `fpga_control\HANDOFF.md` 和 `fpga_control\README.md`，核对所有数字、文件列表、函数签名/路径与当前源码是否一致，列出发现的偏差（先记录在回执中，勿擅自大改）。

**核对重点**：
- 验证数字（2275 / 271）与 V1/V2 实测结果一致
- `HANDOFF.md` 中仍指向旧副本 `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` 的路径清单
- 源码文件清单、行数、objectName、命令行参数与当前 `fpga_control\src\` 实际代码是否存在出入

---

## 二、暂不交给本机新会话的项目（需对应硬件/环境或后续决策）

| 编号 | 项目 | 阻塞条件 / 归属 |
| --- | --- | --- |
| H1 | **真机 FPGA 联调实测** | 用户亲自接真机测试（见下方实测记录要点） |
| E1 | **PAimage.exe 本体重新编译** | 本机缺 CUDA / vcpkg 构建依赖，需在有完整编译环境的机器上验证 |
| E2 | **MSVC 版 Qt 套件构建** | 本机仅有 MinGW 版 Qt 6.8.0，无 MSVC 版 Qt |
| C1 | **补“空闲 + 无设备点停止 → 停止未确认 → 拒关”界面自检** | 涉及改测试代码，等第一版上机反馈后再统一合入 |
| D1 | **是否放宽“停止未确认”关窗限制 / 是否 `git init` / 何时并回原件** | 待用户实测后决策 |

---

## 三、发给新会话的直接指令（可整段复制）

```text
请按 D:\Antigravity\PAEFPGAMODULE\fpga_control\VERIFICATION_CHECKLIST.md 中的“一、交给新会话执行的验证任务（V1–V6）”逐项执行验证。
硬约束：
1. 只执行验证和文档核查，不要修改任何源码文件。
2. 严禁修改原件 Z:\scz\正点原子\上位机 和旧副本 D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本。
3. 严禁修改用户真实参数文件 C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini。
完成后，请严格按清单末尾的“回执模板”把逐项原始结果、退出码、关键数字和发现的问题整理给我，我要回传给主会话。
```

---

## 四、新会话验证回执模板

```markdown
### 验证回执（PAimage_FPGA）

- **执行时间**：YYYY-MM-DD HH:MM
- **工作区**：`D:\Antigravity\PAEFPGAMODULE`

| 项目 | 结果（PASS / FAIL / SKIP） | 退出码 | 关键实测输出 / 证据 |
| --- | --- | --- | --- |
| V1 `build.cmd -Test` | | | 引擎 checks / 界面 checks / 是否走联接 / 新 exe 大小 |
| V2 `run_harness.cmd` | | | 4 套 BUILD & RUN 状态 / 末行状态 |
| V3 `verify_original.py` | | | `ORIGINAL UNTOUCHED`? / 改动文件清单 |
| V4 `real_run.ps1` | | | 窗口标题 / responding / closed / INI 是否未变 |
| V5 离屏截图检查 | | | PNG 数量 / 抽查观感（有无截断或错位） |
| V6 文档一致性复核 | | | 发现的偏差列表（行号 + 问题描述） |

#### 异常日志或需主会话跟进的问题
- （若无写“无”）
```
