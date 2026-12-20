# HANDOFF —— PAimage 的 FPGA 控制独立程序（Qt 重写）

> **更新：2026-12-19**（已向用户做过最终汇报；本版按用户要求补全来龙去脉与细节）
>
> 怎么读：**第一部分（§1–§7）写给项目所有者**，讲手里有什么、怎么用、要决定什么；
> **第二部分（§8–§20）写给接手的 agent**，讲前因后果、设计取舍、代码地图、验证证据和坑。
> 两边都以本文为准；本文与源码不一致时以源码为准，并请顺手改本文（约定见 §20.5）。
>
> **现状一句话：目标已完成，能做的验证全部通过，已向用户汇报。当前没有进行中的任务。**
> 等用户决定的事在 §5；没验证过的事在 §10.2，汇报时必须照实说。

---

## 目录

**第一部分 写给用户**

1. 你手里有什么
2. 怎么用
3. 怎么重建和自检
4. 做到了什么程度
5. 等你决定的事
6. 想把改动并回原件时
7. 和下一位 agent 接续

**第二部分 写给接手的 agent**

8. 约束（必须遵守）
9. 来龙去脉
10. 现状清单
11. 系统结构
12. 设计决策
13. 代码地图
14. 行为对照：Win32 面板 → Qt
15. 自检、模拟固件、沙箱
16. 构建系统
17. 验证证据与复现命令
18. 踩过的坑（按发生顺序）
19. 修改指南与可能的后续任务
20. 验证工具、临时工作区、清理、文档维护

---

# 第一部分 写给用户

## 1. 你手里有什么

| 东西 | 位置 |
| --- | --- |
| 可直接运行的程序 | `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\fpga_control\bin\PAimage_FPGA.exe` |
| 工程源码 | `…\上位机_副本\fpga_control\`（Qt 界面约 5000 行，含构建脚本和文档） |
| 使用说明 | `…\fpga_control\README.md` |
| 本交接文档 | `…\fpga_control\HANDOFF.md`（就是你正在读的这份） |

- **原件没动。** `Z:\scz\正点原子\上位机` 全程只读，收尾时用开工前的存证核对过：131 个文件无增删改，107 个源码哈希一致。
- **它只控制 FPGA。** 不启动采集卡，不保存采集数据。协议、时序编译、状态机、参数文件用的还是 PAimage 里那份引擎源码——两个程序编译同一个文件，以后改协议只改一处。
- **界面是 Qt 6 重写的**，风格按你截图里的那个程序（标题“光声内窥实时成像系统-fa16bc8”）做成深色仪表风格。
- **和 PAimage 共用参数文件和串口**：`%LOCALAPPDATA%\PAimage_FPGA\fpga_axes_v7.ini` 两边通用；同一个 COM 口不能两个程序同时连。
- `bin` 文件夹自带 Qt 运行库（20 个文件，约 33 MB），整个文件夹拷到别的机器也能用。

## 2. 怎么用

### 首次接真机联调的建议顺序

1. **接线和串口**：115200 8N1；J3 是 3.3 V 逻辑，GND 用 J3-37 / J3-39（界面上也有这行提示）。
2. **打开程序**，左上角串口框里是你参数文件里的口（现在是 COM9）。点 **连接 / 验证固件**：程序打开串口并核对固件版本和能力，不匹配会直接给原因（比如“固件能力不匹配”“需要 PAF8 v6.7”）。
3. **参数**：左栏改任何一项都会立刻离线编译一遍，时序页跟着变，有错会显示原因。**离线检查**只预览不发送；**保存参数**才写参数文件。
4. 先点 **测试10步**：只配置扫描轴的快速测试，跑完确认空闲。适合第一次确认链路。
5. 再点 **测试本轮**：按当前启用的输出跑完整一轮。**注意它会真的驱动电机，并且按参数打开激光（含预热）。**
6. **停止 FPGA** 发 STOP 并确认空闲；**急停 FPGA** 立即发 STOP，不读、不存当前参数。
7. 看结果：右侧“运行状态”页是固件回报的实测计数；右下状态框是控制引擎的最新状态；最底下“运行日志”是完整流程。

### 四条注意事项

- **没接设备时别点“停止”或“急停”。** 点“停止”时程序会打开串口发停止命令，设备不在就判为“停止未确认”，窗口随之拒绝关闭。
  这是从原 Win32 面板继承的安全行为：要恢复连接、点一次“停止 FPGA”被确认后才能退出；设备根本不在时只能用任务管理器结束进程
  （这个程序没启动过任何输出，结束进程不会影响 FPGA）。
- **“急停”是软件停止**，靠串口发命令。串口断了它停不了 FPGA，不能代替硬件急停。
- **不要和 PAimage 同时连着同一个 COM 口。**
- 在本程序里“保存参数”，PAimage 下次也会用到新参数；反过来也一样。

## 3. 怎么重建和自检

```
fpga_control\build.cmd                      Release 构建并部署到 bin\
fpga_control\build.cmd -Test                构建部署后跑自检（引擎 + 界面层）
fpga_control\build.cmd -Configuration Debug
```

正常情况下 `build.cmd -Test` 末尾是两行 `PASS 2275 checks`（引擎）和 `PASS 271 checks`（界面层），退出码 0。

这条 Qt 的 MinGW 工具链不能在含中文的路径下生成文件，所以 `build.cmd` 会自动建一个英文名的目录联接
`%TEMP%\paimage_fpga_host` 指向上位机目录，经它构建。联接只是别名，文件还在原处。**请留着这个联接。**
在 Qt Creator 里直接配置会遇到同样的限制，源码在中文路径下时请用 `build.cmd`。

## 4. 做到了什么程度

| 验证 | 结果 |
| --- | --- |
| 引擎自检（MSVC、MinGW × Release、Debug 四套） | 都是 `PASS 2275 checks`，与改动前完全一致 |
| 界面层自检（模拟固件走完整流程） | `PASS 271 checks` |
| 删掉 `build\` 后用一条命令重建 | `build.cmd -Test` 退出码 0 |
| 真实启动和关闭 | 窗口正常响应，退出码 0，你的参数文件修改时间没变 |
| 截图核对 | 演示参数和你的真实参数副本各 9 张，版面无截断 |
| 原件未被改动 | 核对结果 `ORIGINAL UNTOUCHED` |

**没有验证的（重要）：**

- **没有接真 FPGA 测试过。** 所有串口流程是用模拟固件走通的。协议和状态机是引擎原有代码，但新界面和真机的联调还没做——这是下一步最该做的事。
- **PAimage.exe 本体没有重新编译。** 本机缺它的构建依赖。引擎那一个文件在 MSVC Release/Debug 下自检通过，头文件只加了声明，PAimage 的 `main.cpp` 和构建文件没动；但“PAimage 能完整编译并运行”没有实测证据。
- **Qt 程序只用 MinGW 构建过。** 本机没有 MSVC 版的 Qt。

## 5. 等你决定的事

| 事项 | 现状 | 我的建议 |
| --- | --- | --- |
| 真机联调 | 没做 | 做。按 §2 的顺序，先“测试10步” |
| “停止未确认”时窗口关不掉 | 继承自原面板；没接设备点停止也会触发 | 先保持。要放宽“从未连接过”的情况属于行为变更，告诉我范围即可 |
| PAimage.exe 重新编译 | 没做（缺依赖） | 在有 CUDA/vcpkg 环境的机器上编一次，确认没被头文件改动影响 |
| 纳入 git | 副本目录不是 git 仓库 | 建议 `git init`，把 `fpga_control\` 和 4 个引擎文件的改动作为一次提交 |
| 并回原件 | 改动只在副本里 | 联调通过后再并，做法见 §6 |

## 6. 想把改动并回原件时

并回 `Z:\scz\正点原子\上位机` 需要动的只有这些：

1. 替换 3 个引擎文件：`src\fpga_control.h`、`src\fpga_control.cpp`、`src\fpga_help.inl`。
2. 新增 1 个文件：`src\fpga_frontends.inl`。
3. 整个 `fpga_control\` 文件夹（放在 `src\` 的旁边——它要编译 `..\src\fpga_control.cpp`，
   引擎自检还会包含 `..\tests\` 里的文件，所以不能单独挪走）。不用带 `.mimosa` 隐藏目录。
4. 并回后重新编译一次 PAimage。PAimage 自己的构建文件不需要改。

并回后原件的自检数应该仍是 2275；界面的 `build.cmd -Test` 在中文路径下会自动走联接。

## 7. 和下一位 agent 接续

直接把下面这段发给它即可：

```
先完整阅读 D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\fpga_control\HANDOFF.md。
硬约束：原件 Z:\scz\正点原子\上位机 只读，一切在副本里做；源码只能用 Write/Edit 工具写。
读完后先用几句话告诉我你对现状的理解，再开始我交代的事。
```

交接前如果想自己确认一遍状态，跑 §3 的 `build.cmd -Test` 看两行 PASS 即可。

---

# 第二部分 写给接手的 agent

## 8. 约束（必须遵守）

1. **用户原话：“所有操作都在副本上做，别直接改原件。”**
   - 原件：`Z:\scz\正点原子\上位机` —— 只读。连文件时间都不能变。
   - 副本：`D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\` —— 一切改动在这里。
   - 每轮工作收尾时跑一次原件核验（§17 命令 3），应输出 `ORIGINAL UNTOUCHED`。
2. **环境钩子**：“Bash 直接写源码/安全配置会绕过 Write/Edit 安全扫描”。
   源码、配置一律用 Write/Edit 工具；`sed -i`、重定向写文件会被拦。跑脚本生成二进制/图标/截图不受限。
3. **凭据**：“配置凭据时：只从环境变量或密钥服务读取；源码、示例和测试都不要写入可用的凭据字面量。”
   本项目没有凭据，保持这样。
4. **不要对目录联接 `rm -rf`**（会删到联接目标里的真实文件）。只用 `cmd.exe //c "rmdir <联接>"`。
5. **长任务（回归、重建）之前先把状态落到本文档。** 用户明确提过这个要求，原因是担心额度中断。
6. **汇报要如实。** 没验证的照实说（见 §10.2），不要把模拟固件的结果说成硬件结果。

## 9. 来龙去脉

### 9.1 背景：这项工作开始时的状况

- **PAimage** 是一个 Win32（MSVC）程序：实时采集 + FPGA 控制混在一起。`src\main.cpp` 约 130 万字节、
  2.8 万行，采集、重建、界面都在里面。顶层工程名 `RoiAnalysisWin32App`，产物就是 `PAimage.exe`
  （版本 1.14.25，源码里是 `kAppVersion = L"1.14.25-FPGA"`）。
- **FPGA 控制引擎**在 `namespace paimage::fpga`：`src\fpga_control.cpp` 加若干 `.inl`（见 §13.1）。
  它通过串口（115200 8N1）控制一块 “PAF8” 固件（FPGA 时钟 50 MHz；引擎按版本和能力位检查：
  分组三轴需要 v6，激光基准下的八路选通需要 v6.7），
  协议：`0x20` 能力、`0x21` CONFIG、`0x22` START、`0x23` STOP、`0x24` STATUS（39 字节）、`0x25` MOTION、`0x26` AUX。
  引擎自带 `selfTest()`，把 `tests\fpga_*_tests.inl` 包进来跑 2275 条检查。
- **引擎和采集的耦合点**（这是“难维护”的根源，也是提取时要小心的地方）：
  - 开关是 `settings.integrated`（“与 PAimage 采集联动”）。`enabled()`、`controlledStartup()`、
    `saveRawOnStart()`、`validateAcquisitionWindow()` 都看它。
  - PAimage 启动采集时调 `prepare()` → `validateAcquisitionWindow()` → `begin()`，结束后调 `halt()`；
    运行中定时调 `poll()`；用 `setAcquisitionActive()`、`setEmergencyStopHandler()` 告诉引擎采集侧的状态。
  - 界面是 `fpga_panel.inl` 里的 Win32 面板，帮助文字在 `fpga_help.inl`，按控件编号查。
- **关键发现：独立模式原本做了一半。** 引擎里早就有 `standaloneMode` 分支、`runStandalone()`
  （“独立控制窗口和消息循环；从不启动采集卡”，标题写的是 “FPGA Control 1.14.24 · 激光基准”）、
  `closeStandalonePanel()`，以及 `tests\fpga_standalone_tests.inl` 自检。
  但全工程**没有任何地方调用 `runStandalone()`**，顶层 CMake 也没有对应目标——
  也就是有引擎分支和测试，却没有可执行入口——独立控制程序一直没有真正做出来。
- **本次工作做的事**：给这半成品接上一个真正的独立程序，界面按用户要求用 Qt 重写，
  而不是去改那 2.8 万行的 Win32 `main.cpp`。

### 9.2 用户说了什么（按顺序，原话与纠正）

| # | 用户原话 | 我的理解 / 纠正 |
| --- | --- | --- |
| 1 | `/goal “Z:\scz\正点原子\上位机\PAimage.exe”，把我的实时采集和控制联合程序中的FPGA控制程序提取出来，我觉得把采集和控制混在一起程序有点难维护了。先把控制部分摘出来做个单独的控制程序。` | 目标。 |
| 2 | `把独立出现来的控制程序交互界面用Qt重写一下，本机应该有完整的工具链，风格可以参考这个程序界面"D:\zzx\data\realtimeImaging\PAERealTimeImaging_fa16bc8_20261216\bin\PAimageReceiverDiagnostics.exe"` | 界面用 Qt；风格参考该程序。 |
| 3 | `界面风格你看的是这个程序吗，怎么我看你看的截图不太一样，按我截图的这个程序来。`（附截图） | **纠正**：我一开始看的不是这个程序的界面。风格以**用户截图里的那个程序**（标题“光声内窥实时成像系统-fa16bc8”，深色仪表风格）为准。教训：用户给了截图，截图就是权威。 |
| 4 | `所有操作都在副本上做，别直接改原件。` | **硬约束**。随后对原件做了全量存证再复制成副本，之后只改副本。 |
| 5 | `跑回归前写一份详细的HANDOFF在工作区，防止额度不够中断了` | 担心中断，要求状态落盘。长任务前先更新本文档。 |
| 6 | `更新一下HANDOFF文档，确保交接的是最新状态。把要注意的细节都写进去，包括写给我看的和写给接手的agent看的…` | 即本版。 |

沟通习惯：用户用中文、话短、直接下指令；汇报时给路径、命令和数字，别铺垫。

### 9.3 时间线（按文件时间戳还原，2026-12-18 晚 — 12-19 上午）

| 时间 | 做了什么 |
| --- | --- |
| 12-18 23:48 | 对原件存证：全量清单（131 个文件的大小和时间）+ 源码哈希（107 个）；复制为副本并核对 |
| 12-18 23:50 – 12-19 00:11 | **改动前基线**：写独立的小 harness（`baseline\harness.cpp` + 两套构建脚本），MSVC/MinGW × Release/Debug 四套都 `PASS 2275 checks` |
| 12-19 00:20 – 01:18 | 引擎新增前端入口（只增不改）；Qt 工程骨架（图标、QSS、版本信息、`ControlEngine`、各头文件、模拟固件、转发编译单元） |
| 12-19 01:03 – 02:56 | Qt 界面源码：参数表单、主窗口、时序图、通道表、入口、`build.ps1` / `build.cmd` |
| 12-19 02:17 – 02:51 | 首次配置与构建（撞上中文路径问题，见 §16）；首次自检跑通 |
| 12-19 02:44 – 03:00 | 风格与换行探针；真实启动脚本 `real_run.ps1` |
| 12-19 03:00 – 03:22 | 回归脚本 `run_harness.cmd`、原件核验脚本 `verify_original.py` |
| 12-19 03:24 – 03:32 | `build.cmd -Test` 打通；截图逐页检查并修版面（界面自检 265 → 268） |
| 12-19 09:05 – 09:14 | 轮询改为“变了才写”（+3 条自检 → 271）；README 更新；四工具链回归重跑；原件再核验；删 `build\` 后干净重建；HANDOFF 初版 |
| 12-19 上午 | 向用户做最终汇报（摘要见 §10.4） |
| 12-19 汇报之后 | 按用户要求重写本文；对照引擎源码补全前因（`runStandalone()` 无人调用等）；把存证和验证脚本搬进工程 `fpga_control\tools\verify\` 并重跑确认 |

## 10. 现状清单

### 10.1 已完成并验证

- 独立程序 `PAimage_FPGA.exe`（Qt 6 Widgets，MinGW 构建），部署在 `fpga_control\bin\`。
- 两个前端共用一份引擎源码；对引擎源码只做了新增（§13.1）。
- 一条命令构建 + 部署 + 自检（`build.cmd -Test`），从干净目录验证过。
- 文档：`README.md`（使用）、`HANDOFF.md`（本文）。
- 验证工具与原件存证的持久副本：`fpga_control\tools\verify\`（§20.1），不参与构建。
- 上一轮收尾时还做了：删掉重建生成的 `fpga_control\build\`（工程目录现在是 `bin\ src\ resources\ tools\` 加三个文件）；
  删掉我手建的临时联接 `%TEMP%\pa_fpga_work\host`（保留 `%TEMP%\paimage_fpga_host`）。

### 10.2 未验证 / 未完成（汇报必须照实说）

1. **没有真 FPGA 硬件测试。** 所有串口流程是模拟固件走通的。
2. **Qt 程序只用 MinGW 构建过**；MSVC 版 Qt 本机没有。
3. **PAimage.exe 本体没有重新编译**（本机缺 CUDA/vcpkg 等构建依赖）。
4. **不是 git 仓库**，没有提交记录。
5. **最后一轮改动后没有再跑 `build.cmd -Test`。** 09:10 的干净重建之后只改了文档（`README.md`、本文）并新增
   `tools\verify\`（已确认 `CMakeLists.txt` 没有通配，该目录不参与构建；`bin\PAimage_FPGA.exe` 仍是 09:10 的那份，
   1,360,351 字节）。**接手后第一件事：跑一次 `build.cmd -Test`**，期望 `PASS 2275 checks` / `PASS 271 checks`、退出码 0。
6. **本文最后一轮编辑后只做了结构检查**（标题连续、交叉引用有效、无旧脚本路径），没有逐行通读；发现错漏直接改。
7. 用户在收尾时说明额度将尽，要求把未验证项交给下一位——即以上 5、6 两条，以及 §10.2 原有的 1–4 条。

### 10.3 已知限制与继承行为

- **停止未确认 → 窗口不退出。** 引擎 `halt()` 最多发 2 次 STOP，仍失败则 `uncertain=true` → `active()` 为真 →
  `confirmStopped()` 返回 false → `closeEvent` 拒绝关闭。没接设备时点“停止/急停”同样进入这个状态。
  这与原 Win32 面板一致，是刻意保留的安全行为；是否放宽由用户决定。
  已对照引擎源码确认：`halt()` 在未连接时会先尝试打开串口发 STOP（串口名取 `runPort`，否则前端给的
  `portSource()`），打不开就 `uncertain=true`；`closeStandalonePanel()` 见 `active()` 为真再调 `halt()`，
  仍失败则拒绝关闭。没有真机复现；界面自检里目前只有“运行中丢 STOP”那一条，
  “空闲 + 无设备点停止”还没有对应的自检（见 §19.4 第 8 项）。
- **窗口标题后缀是固定文字** “· 激光基准”（沿用 Win32 独立窗口的标题写法），不随同步模式变化。
- 引擎源码在 MinGW `-Wall -Wextra` 下有 86 条风格类告警，全部在原有的单行风格代码上；新增文件无告警。
  MSVC 的 harness 用 `/W3`，不报这些。
- Win32 面板里独立窗口的标题文字仍写 “1.14.24”，是引擎里的历史文字，没动。

### 10.4 已向用户汇报的内容（摘要）

交付路径与运行方式；它是什么（同引擎、Qt 界面、只控制 FPGA、共用参数文件和串口）；
副本改动范围（3 改 1 增 + 新工程）；验证表（四工具链 2275、界面 271、干净重建、真实启动、截图）；
五条注意（没接设备别点停止、PAimage 未重编、Qt 只有 MinGW、中文路径用 `build.cmd`、`.mimosa` 是钩子留的）；
建议下一步接真机跑“测试10步”。**接手后不要重复这份汇报，接着往下做即可。**

## 11. 系统结构

### 11.1 总览

```
PAimage.exe（Win32，构建文件未改动）            PAimage_FPGA.exe（Qt 6 Widgets，新）
        │                                                │
        └──────── 同一份控制引擎源码 ─────────────────────┘
          src\fpga_control.cpp
            ├─ #include "fpga_panel.inl"        Win32 面板（PAimage 用）
            ├─ #include "fpga_help.inl"         帮助文字，按控件编号
            ├─ #include "fpga_sync.inl" "fpga_sequence.inl" "fpga_aux.inl" "fpga_final_return.inl"
            ├─ #include "../tests/fpga_*_tests.inl"   自检
            └─ #include "fpga_frontends.inl"    ★新增：前端无关入口（26 行转调）
```

Qt 程序把引擎编成一个静态库：`fpga_control\src\core_engine.cpp` 只有 11 行，
`#include PAIMAGE_ENGINE_SOURCE`（宏指向 `..\src\fpga_control.cpp`）。

### 11.2 引擎里必须知道的内部行为

| 函数 / 状态 | 行为 |
| --- | --- |
| `active()` | `running \|\| uncertain` |
| `testing()` | `benchTesting && active()` |
| `ready()` | `prepared \|\| running` |
| `startTestRun(draft, quick, e)` | 采集或 FPGA 未停时拒绝；`quick=true` 是“测试10步”，否则“测试本轮” |
| `pollTestRun()` | 只在测试中且状态未确认时工作 |
| `poll()` | STATUS 查询用 `std::async`，节流 1000 ms（`nextQueryTick`） |
| `halt(e)` | 未连接时先尝试打开串口（`runPort`，否则前端的 `portSource()`），打不开 → `uncertain=true`；然后做 2 个尝试，每个发一次 STOP 再查一次 STATUS；都未确认 → `uncertain=true` 并关串口 |
| `closeStandalonePanel()` | 确认空闲后返回 true；空闲时**不发** STOP |
| `configPath()` | 每次调用时读环境变量，所以改 `LOCALAPPDATA` 能重定向参数文件（沙箱靠这个） |
| 参数文件 | `%LOCALAPPDATA%\PAimage_FPGA\fpga_axes_v7.ini`，找不到时回退到旧的 `fpga_*_v?.ini` |

**所有引擎入口都必须在 UI 线程调用**——串口不是线程安全的。Qt 层的 `ControlEngine` 是单例，只做转调和信号转发。

### 11.3 Qt 层数据流

```
ParameterForm ──changed()──▶ MainWindow ──▶ refreshViews()：状态栏、使能、时序图、状态页
     │ draft() = { settings, compiled, error }       ▲
     │ 每次 editing 后 build()：表单 → Settings → fpga::compile()   │ 250 ms 定时器 pollNow()
     └───────────────────────────────────────────────────────────────┘
MainWindow 的按钮 ──▶ ControlEngine ──▶ fpga:: 前端入口 ──▶ 引擎
ControlEngine::observe()：引擎状态文字变了才发 statusChanged()
```

- `MainWindow`：左栏固定 400 px（`kControlPanelWidth`）：连接组、运行组、参数组（按钮 + `ParameterForm` 放在 `parameterScroll` 里）、运行日志。
  右侧 `displayTabs` 三个页签：`ChannelTable`、`TimingChart`（带工具栏）、`RunStatusPage`。
  定时器 `kPollIntervalMs = 250`：`pollNow()` = 测试中调 `pollTest()` + 状态页 `refresh()` + `refreshViews()`。
- `ParameterForm`：七个组——运动轴角色、扫描轴、平移轴、旋转轴、任务（截面/角度/预热/电机表/末步复位）、同步、八路选通。
  `build()` 以 `m_base`（已保存设置）为底稿，**从不改 `integrated` / `saveRaw`**，所以独立程序保存时不会动 PAimage 的采集选项。
  `m_parking` 是个隐藏父控件，放 `portEdit()` 和 `lockToggle()` 这两个由主窗口/别的组“领养”的控件。
- `ChannelTable`：`QTableWidget` 8 行 × 6 列（名称0 / 启用1 / 低有效2 / 频率3 / 脉宽4 / 延迟5）。蓝色数值是由基准频率算出来的，不可编辑。
- `TimingChart`：画的是引擎 `compile()` 的结果（`Compiled` + 8 条 `timing::Lane`），从不碰硬件。
  显示模式 `Pins` / `Switches`；总览、细节、缩放、平移、点击选行、双击放大、滚轮缩放；视图变化发 `rangeChanged()`。
- `RunStatusPage`：六项数值（运行编号、状态、故障码、输出空闲、观察时间、START 往返）、8 路实测计数表、
  一个只读文本框 `statusDetails`（内容是引擎的 `describeLastRunStatus()`）。

## 12. 设计决策

| # | 决定 | 备选 | 为什么 |
| --- | --- | --- | --- |
| D1 | **一份引擎，两个前端** | 复制一份引擎给独立程序改 | 用户的痛点是可维护性；复制会让协议和时序逻辑出现两份 |
| D2 | **引擎入口写成新增的自由函数**（`fpga_frontends.inl`，在 `fpga_control.cpp` 内部包含，能访问面板用的同一批内部状态） | 把引擎重构成类 / 拆出核心库 | 风险最小：PAimage 路径一行没变，自检数仍是 2275 就是证据。重构 2.8 万行 `main.cpp` 依赖的引擎风险太高，也不是用户要的 |
| D3 | **Qt 工程放在宿主树的子目录** `fpga_control\`，顶层 CMake 不动 | 单独仓库 | 引擎要 `..\src` 和 `..\tests`；PAimage 的构建环境（CUDA、vcpkg）本机不全，不碰最安全 |
| D4 | **经 ASCII 联接构建** + 转发编译单元 + CMake 守卫 | 把工程搬到英文路径 | 文件留在用户指定的位置；联接对用户透明 |
| D5 | **自检做进程序里**（`--test-fpga`），用模拟固件 + 沙箱 | 单独的测试工程 | 一条命令覆盖引擎 2275 条和界面流程；不需要串口和硬件 |
| D6 | **控件编号沿用 Win32 面板**（`help::` 常量 = `fpga_help.inl` 的控件号） | Qt 侧另编一套 | 两个前端的提示文字来自同一处，不会讲得不一样 |
| D7 | **继承两条安全行为**（急停不读表单；停止未确认不许退出） | 放宽 | 改变安全语义应由用户决定；已在 README 和汇报里标明 |
| D8 | **轮询刷新“变了才写”** | 每次刷新全部重设 | 250 ms 一次全量重设会打断正在编辑的单元格和文本选区 |
| D9 | 表单每次编辑都重新编译草稿（`collect → compile → 预览`），与 Win32 面板同节奏 | 延迟编译 | 校验提示与原面板一致 |
| D10 | 模拟固件的“运行完成”由测试显式置 `finished` | 按回复次数自动完成 | 自动完成会让流程对不上，测试不可控 |

## 13. 代码地图

### 13.1 引擎（副本 `src\`，★ = 本次改过）

| 文件 | 大小 | 内容 |
| --- | --- | --- |
| ★ `fpga_control.h` | 155 → 183 行 | 公共接口（`Settings`、`Compiled`、`Wave`、`RunStatusSnapshot`、`DaqTiming`、Win32 面板接口）+ 末尾新增前端入口声明 |
| ★ `fpga_control.cpp` | 797 → 801 行 | 引擎主体：串口、编译、状态机、消息循环；包含下面各 `.inl`。改了 6 行 |
| ★ `fpga_frontends.inl` | **新**，26 行 | 前端入口实现 |
| ★ `fpga_help.inl` | 200 → 203 行 | 控件帮助文字；把方向按钮文字提成 `directionHelpText()` |
| `fpga_panel.inl` | 63 KB | Win32 面板（`createPanel`、`lockControls`、`closeStandalonePanel`、消息处理） |
| `fpga_sync.inl` / `fpga_sequence.inl` / `fpga_aux.inl` / `fpga_final_return.inl` | | 同步时序编译、序列、AUX（选通/外控）、末步复位 |
| `fpga_motion.h` / `fpga_timing.h` | | 运动编译接口、时序通道（`timing::Lane`、`timing::Range`） |

对引擎的逐项改动（都是新增）：

- `fpga_control.h`：新增 “Front-end neutral entry points” 一节（§14.4 列了全部函数）和
  `using ExchangeSimulator = std::function<bool(uint8_t, const std::vector<uint8_t> &, uint8_t, std::vector<uint8_t> &, std::wstring &)>`。
- `fpga_frontends.inl`：26 行薄转调。`confirmStopped` 调 `closeStandalonePanel()`，失败时把引擎状态文字作为原因返回。
- `fpga_control.cpp`：`previewPanel` 写文件改用 `std::filesystem::path`（MinGW 也能编译）；新增 `portSource`
  （空闲时 STOP 可从前端读串口名）；`#include "fpga_frontends.inl"`。
- `fpga_help.inl`：`directionHelpText()`。

### 13.2 PAimage 主程序对引擎的调用（`src\main.cpp`，按用途）

| 阶段 | 调用 |
| --- | --- |
| 启动 / 配置 | `enabled()` `controlledStartup()` `saveRawOnStart()` `daqTimeGateEnabled()` |
| 启动采集前 | `prepare()` `validateAcquisitionWindow()` `ready()` `scanTriggerCount()` `preparedDaqTiming()` `DaqTiming` `kClockHz` |
| 采集中 | `begin()` `lastStartBracket()` `describe()` `setAcquisitionActive()` `poll()` `testing()` `active()` `warmingUp()` `finalReturnActive()` `describeLastRunStatus()` |
| 结束 | `halt()` `close()` |
| 界面与菜单 | `showPanel()` `kMenuId` `processMessage()` `previewPanel()` `selfTest()` `capturePresetSettings()` `setEmergencyStopHandler()` |

其它提到 FPGA 的 PAimage 文件：`app_update.cpp`、`mc410t_delivery_network.cpp`、`realtime_imaging.cpp/.h`、
`ui_shell.cpp`、`daq_slot_gate.h`、`emergency_stop.h`。**这些本次都没碰。**

### 13.3 引擎自检（副本 `tests\`）

`fpga_selftest` 的内容在 `tests\fpga_*_tests.inl`（axes、aux、bench、daq_gate、direction、final_return、
final_return_transport、laser、motion、panel、q_estop、scan_count、sequence、standalone、sync），
由 `fpga_control.cpp` 包含进 `selfTest()`。回归 harness 是我自己写的，不在 PAimage 的 CMake 里（§17）。

### 13.4 Qt 工程（`fpga_control\`，约 5000 行）

| 文件 | 行数 | 职责 |
| --- | --- | --- |
| `CMakeLists.txt` | 82 | `project(PAimageFpgaControl VERSION 1.14.25)`；静态库 `pa_fpga_core`（只含 `core_engine.cpp`）+ 可执行目标 `PAimage_FPGA`；非 ASCII 路径守卫 |
| `build.cmd` | 2 | 转调 `tools\build.ps1` |
| `tools\build.ps1` | 155 | 构建部署全部逻辑（§16） |
| `tools\make_icons.py` | — | 生成 `resources\icons\*.png` |
| `tools\verify\` | — | 交接用的验证工具（§17、§20.1）：原件存证两份、`verify_original.py`、引擎回归 harness 及两个构建脚本、`real_run.ps1`；不参与 Qt 工程构建 |
| `src\AppInfo.h` | 7 | `kVersion = "1.14.25"`（取 PAimage 当前发布号）、`kExecutable` |
| `src\core_engine.cpp` | 11 | 转发编译单元 |
| `src\main.cpp` | 247 | 入口与四种模式（§15.4） |
| `src\ControlEngine.h/.cpp` | 64 / 187 | 引擎的 Qt 封装（单例） |
| `src\MainWindow.h/.cpp` | 102 / 602 | 主窗口 |
| `src\ParameterForm.h/.cpp` | 164 / 954 | 参数表单 |
| `src\ChannelTable.h/.cpp` | 47 / 168 | 输出通道表 |
| `src\TimingChart.h/.cpp` | 73 / 549 | 时序图 |
| `src\RunStatusPage.h/.cpp` | 35 / 187 | 运行状态页 |
| `src\SimulatedFirmware.h` | 179 | 沙箱 + 模拟固件 + `spin()` |
| `src\UiSelfTest.h/.cpp` | 16 / 949 | 界面层自检、`demoSettings()` |
| `src\FpgaControls.h/.cpp` | 52 / 41 | `Draft` 结构、`help::` 编号常量、数值格式函数（`preciseText` `compactText` `readNumber` `readPositiveInteger`） |
| `resources\styles.qss` | 185 | 样式表 |
| `resources\app.ico` `app.rc` `resources.qrc` `icons\` | | 图标与版本信息（产品名 “PAimage FPGA Control”） |

## 14. 行为对照：Win32 面板 → Qt

### 14.1 控件 / 帮助编号（`FpgaControls.h` 的 `namespace help`，等于 `fpga_help.inl` 的编号）

| 编号 | 含义 | Qt 侧 objectName |
| --- | --- | --- |
| 1 / 10 | 与 PAimage 采集联动 / 保存原始数据 | 独立程序不显示（Win32 独立模式同样隐藏） |
| 2 | 串口 | `portEdit` |
| 3 / 4 / 5 / 6 | 连接 / 保存 / 离线检查 / 停止 | `btnConnect` `btnSave` `btnOfflineCheck` `btnStop` |
| 7 / 8 | 受控启动 / DIR 时间 μs | `check7` / `help8` |
| 11 / 12 / 13 | 测试10步 / 测试本轮 / 急停 | `btnTestTenSteps` `btnTestRound` `btnEmergency` |
| 20 + 轴 | 电机初始 DIR 电平 | `dirMotor0..2`、`dirScan` `dirTranslation` `dirRotation` |
| 40 | 运动轴角色顺序 | `axisOrder` |
| 41 | DAQ 输出区间 | 只读标签 |
| 42 / 43 | 换段等待 μs / 每次脉冲数（+1 为旋转） | `help42` `help43` `help44` |
| 47 / 48 / 49 | 激光稳定等待 s / 截面数 / 角度数 | `help47` `help48` `help49` |
| 50 – 58 | 每周期 STEP、截面数、基准频率、扫描标定、平移标定、脉冲/圈、减速比、位置稳定、采集窗口 | `help50` … `help58` |
| 60 / 61 / 65 / 66 | 按距离 / 按角度 / 距离 μm / 角度 ° | `check60` `check61` `help65` `help66` |
| 67 / 68 | 平移 / 旋转每步脉冲 | `help67` `help68` |
| 70 – 74 | 扫描 / 平移 / 旋转摘要、平移 / 旋转 STEP 速率 | 只读标签，没有 `help<n>` 控件（73、74 只在分组模式存在） |
| 84 – 88 | 八路选通使能、计时起点、每路保持、摘要、外控报警 | `check84` `help85` `help86`；87、88 是只读标签的提示 |
| 90 / 91 / 92 | 末步复位：电机 1 / 2 / 3 | `check90` `check91` `check92` |
| 93 / 94 | 末步复位摘要 / 锁定周期至最高 Q | 93 是摘要标签的提示；94 是复选框 `lockToggle` |
| 100 + 10×通道 + 字段 | 通道的 启用0 / 低有效1 / 频率2 / 脉宽3 / 延迟4 | `channelEnable<n>` `channelActiveLow<n>` |
| 200 + 0/1 | 电机脉冲 / 运动段 | 表格 |
| 300 – 320 | 时序图、范围框、总览、细节、导航、显示模式、标题 | `btnOverview` `btnDetail` `btnZoomIn` `btnZoomOut` `btnPanLeft` `btnPanRight` `rangeStart` `rangeSpan` `btnApplyRange` `displayMode` |
| 401 | 接地说明 | 标签 |

> 表里“`help<n>` / `check<n>`”是 Qt 数值框 / 复选框的 objectName 约定，自检靠它找控件。
> 个别控件（串口、轴顺序下拉、DAQ 区间、锁定 Q）用的是专门的名字，见上表。
> 表中写“只读标签”的编号只用于提示文字，`fpga_help.inl` 里仍然要有对应条目。

### 14.2 其它 objectName

`linkState` `fpgaState` `parameterState`（底部状态栏三项）、`channelCaption` `parameterHint` `timingStrip`（各页标题条）、
`parameterScroll`（左栏参数滚动区）、`taskPage` `formParking` `formError`、`displayTabs`、
`channelTable`、`statusTable` `statusDetails`。

### 14.3 一致性要点（改任何一边时另一边会受影响）

- 帮助文字只有一份：新控件的提示要加进 `fpga_help.inl`，两个前端才会同时有。
- 状态文字由引擎产生（`standaloneMode` 下是独立程序措辞，例如“参数已保存；点击测试按钮时下发 FPGA。”），Qt 层不自己编状态句。
- “测试”不自动保存：`startTest(draft, …)` 用的是表单当前值，没保存也照用；与 Win32 面板一致。
- 连接时（`onConnect`）会先保存再连接，与 Win32 面板的 `collect` 行为一致。

### 14.4 引擎前端入口全表（`namespace paimage::fpga`）

```
channelName(i) / channelPin(i) / directionPin(axis) / switchPin(bit) / directionLabel(axis, high)
useStandaloneTexts()             独立程序的措辞
savedSettings() / saveSettings(next)
setPortSource(fn)                空闲时 STOP 从前端读串口名
deviceConnected() / connectDevice(err)
startTest(draft, quick, err)     quick = 测试10步，否则测试本轮
pollTest()                       测试中每秒约 4 次
confirmStopped(err)              STOP 直到空闲；返回 false 时程序不得退出
statusText() / controlHelp(id) / directionHelp(axis, high)
setExchangeSimulator(fn)         仅离线自检
```

`ControlEngine`（Qt 封装）：`instance()` `beginStandalone()` `statusText()` `connected()` `active()` `ready()` `testing()`
`warmingUp()` `finalReturnActive()` `savedSettings()` `saveSettings()` `setPortProvider()` `connectDevice(err)`
`startTest(draft, quick, err)` `stop(err)` `pollTest()` `confirmStopped(err)` `lastRunStatus()`
`describeLastRunStatus()` `lastStartBracket(sent, ack)` `channelName()` `directionName()` `channelPin()`
`directionPin()` `switchPin()` `help(id)` `directionHelp()`；信号 `statusChanged`、`eventHappened`。
`observe()` 只在引擎状态文字变化时才发信号；`pollTest()` 额外把以 “FPGA 测试” 开头的状态写进日志。

`MainWindow`：`parameterForm()` `timingChart()` `runStatusPage()` `button(name)` `rangeEdit(name)` `displayMode()`
`logText()` `statusText()` `pollNow()` `setInteractive(false)`（自检/截图用，关掉弹窗）；信号 `closeRefused(reason)`。

`ParameterForm`：`taskPage()` `channelTable()` `portEdit()` `lockToggle()` `loadFrom()` `adoptSaved()` `refresh()`
`draft()` `base()` `lanes()` `directions()` `isDirty()` `updateEnabledStates()` `timingTitle()` `finalReturnSelection()`；信号 `changed()`。

## 15. 自检、模拟固件、沙箱

### 15.1 界面层自检（`UiSelfTest.cpp`，271 条）

| 函数 | 覆盖 |
| --- | --- |
| `checkEntryPoints` | 前端入口的基本契约 |
| `checkFormBasics` | 参数往返、校验提示、使能规则（对应原 `fpga_panel_tests`） |
| `checkFormFixtures` | `scan_test` / `sync_test` 固定参数、全新默认值、不整除分组的提示、重复应用幂等 |
| `checkGroupedModes` | 分组手动周期的列位置、Q 锁定、仅基准、八路选通、末步复位顺序（“电机1 → 电机3”，引擎按 平移→扫描→旋转 的次序动）、已下发时冻结、方向按钮、旧式同步隐藏分组字段 |
| `checkChart` | 行数 14/9、选行、范围、缩放、平移、细节、禁用通道、地址行、总览、无效参数、鼠标点击选行、双击放大、滚轮缩放 |
| `checkWindow` | 用模拟固件走全流程：空闲打开/关闭不发命令 → 离线检查 → 保存到沙箱 INI → 无效草稿 → 错误固件能力被拒 → 测试10步 → 完成 → 测试本轮（含预热）→ STOP → 运行中掉线 → 中止 → 停止未确认 → 拒绝关闭 → 重试确认 → 关闭 → 急停不读表单 → 丢 START 应答回滚 → 旧固件 v5 / v6.6 被拒 → 工具栏与显示模式 → 最小窗口 1100×700 → 参数页不超宽 → 轮询不改写单元格且保留详情选区 → 空闲安静退出 |

写法：`c.expect(条件, "window: 说明")`；失败数按 `"FAIL: "` 出现次数统计。

### 15.2 模拟固件（`fpgatest::Firmware`，`SimulatedFirmware.h`）

- 构造 `Firmware(major = 6, minor = 7, flags = 0xFF)`；`caps` 是对 `0x20` 的应答。
- 可调：`state`（0 空闲 … 3 已完成，4 故障）、`fault`、`quiescent`、`dropStop`（STOP 不应答）、
  `dropStart`（START 不应答但输出已启动）、`finished`（置 true 后下一次 STATUS 报已完成/空闲）、`counts[8]`。
- 计数：`starts` `stops` `configs` `statusQueries`；最近 payload：`lastConfig` `lastMotion` `lastAux`。
- `handler()` 交给 `fpga::setExchangeSimulator()`。STATUS 在引擎的串口线程上应答，其它命令在 GUI 线程。
- 语义备忘：失败的 STOP 会让引擎发 **2 次** STOP，重试再发 1 次；丢 START 应答时引擎回滚发 1 次 STOP；
  “测试10步”只配置扫描轴（`lastConfig[0] == 1 << motorOrder[0]`）。

### 15.3 沙箱（`fpgatest::Sandbox`）

构造时把 `LOCALAPPDATA` 指到 `%TEMP%\PAimage_FPGA_sandbox_<pid>`，析构时恢复并删目录。
配合 `configPath()` 每次读环境变量，保证自检和截图既不读也不写用户自己的参数文件。

### 15.4 程序模式与退出码（`main.cpp`）

| 模式 | 做什么 | 写哪里 |
| --- | --- | --- |
| 无参数 | 正常启动 | 读共享 INI；只在“保存参数”时写 |
| `--test-fpga` | 引擎 `selfTest()` + 界面层自检 | 报告到 `--log` 指定文件，**不指定则写到 exe 旁边** `fpga_test.log`；引擎自检还会在当前目录写 `final_return_vectors\` |
| `--test-ui` | 只跑界面层自检 | 同上 |
| `--screenshot <前缀> [--ini <文件或目录>]` | 离屏截 9 张图；`--ini` 只是把 INI **拷进**沙箱 | `<前缀>_NN_<view>.png` |

退出码：0 通过；1 有失败项；2 参数错误（弹框）；3 报告写不进去；4 `--ini` 的文件拷不进沙箱。
所以手动跑自检请带 `--log` 并在临时目录里跑，别把 `fpga_test.log` 落在 `bin\`。

截图名：`channels` `timing_overview` `timing_detail` `status_idle` `parameters_1` `parameters_2`
`status_running` `channels_running` `status_done`。截图是 3000×1800（1500×900 逻辑尺寸，2 倍 DPI）。

## 16. 构建系统

### 16.1 `build.ps1` 的步骤

1. 找 Qt 套件：默认在 `%USERPROFILE%\Qt`、`C:\Qt`、`D:\Qt` 下找 `*\*\mingw_64`（或 `*\mingw_64`），取完整路径排在最后的那个；可用 `-QtDir` 指定。
   工具在 Qt 根目录的 `Tools\`：`CMake_64\bin\cmake.exe`、`Ninja\ninja.exe`、`mingw*_64\bin`（取名字最后的）。
2. 宿主树路径含非 ASCII 字符时，在 `%TEMP%`（不行则 `C:\paimage_fpga_build`）建联接 `paimage_fpga_host` → 宿主树。
   已存在时会核对它确实是联接且指向本宿主树，否则重建。**联接保留**，下次构建可增量。
3. `cmake -S <联接>\fpga_control -B …\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DQt6_DIR=<kit>\lib\cmake\Qt6`（Debug 用 `build-debug`）。
4. `cmake --build`。
5. `cmake --install --prefix <联接>\fpga_control\bin`。
6. `windeployqt --no-translations --no-system-d3d-compiler --no-opengl-sw --release|--debug PAimage_FPGA.exe`。
   输出里的 “Translations will not be available” 是 `--no-translations` 的正常提示。
7. `-Test`：在 `%TEMP%\paimage_fpga_test\` 里运行 `PAimage_FPGA.exe --test-fpga --log <该目录>\fpga_test.log`，把报告回显，非 0 则失败。

### 16.2 为什么这么绕：工具链的限制

- 这套 Qt 的 MinGW 工具**无法在含非 ASCII 字符的绝对路径下创建文件**：汇编器报 “can't create … .obj”，
  `moc` 报 “Cannot create …”。相对路径没问题。
- 所以：CMake 的源/构建路径都走联接；宿主树的头文件目录设为 `SYSTEM` include（引擎头在宿主树里，不该因它们的告警中断）。
- `CMakeLists.txt` 开头有守卫：非 MSVC 且当前源目录含非 ASCII 字符 → `FATAL_ERROR`，直接告诉人用 `build.cmd`。
- 引擎通过 `core_engine.cpp` 以 `#include` 方式编入（宏 `PAIMAGE_ENGINE_SOURCE`），目标文件落在工程目录而不是 `..\src`。

### 16.3 其它构建相关事实

- MSVC 在本机的位置不常见：`C:\Program\VC\Auxiliary\Build\vcvars64.bat`（回归脚本是这么调的）。
- 引擎回归 harness（`pa_fpga_work\baseline\`）：`harness.cpp` 调 `fpga::selfTest()`；
  `build_msvc.cmd`：`cl /std:c++17 /utf-8 /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /O2|/Od /MT|/MTd … user32.lib gdi32.lib`；
  `build_mingw.cmd`：`g++ -std=c++17 -municode -Wall -Wextra … -static-libgcc -static-libstdc++ -luser32 -lgdi32`。
  产物 `fpga_selftest_msvc.exe` / `fpga_selftest_mingw.exe`，退出码 0 通过、2 失败。

## 17. 验证证据与复现命令

### 17.1 证据（截至 2026-12-19 11:00）

| 验证 | 结果 | 日志（`pa_fpga_work\logs\`） |
| --- | --- | --- |
| 干净目录重建 + 自检（删掉 `build\` 后） | 退出码 0；引擎 `PASS 2275 checks`；界面层 `PASS 271 checks` | `build_clean.log` |
| 引擎四工具链回归 | MSVC Release/Debug、MinGW Release/Debug 四套均构建 0、运行 0、`PASS 2275 checks`（与改动前基线相同） | `harness_final.log` |
| 原件核验 | 131 个文件无缺失/新增/大小时间变化；107 个源码哈希 0 不同 → `ORIGINAL UNTOUCHED`；副本 104 个文件与原件相同，改 3 增 1 | 屏幕输出 |
| 真实启动/关闭 | 标题 `FPGA Control 1.14.25 · 激光基准`；Responding=True；CloseMainWindow 退出码 0；用户 INI 修改时间不变（2026-12-18 22:09:16） | 屏幕输出 |
| 截图 | `shots\v2_demo_*.png`、`shots\v2_real_*.png` 各 9 张；放大裁切在 `shots\crops2\` | 文件 |
| 部署目录 | 20 个文件约 33 MB；`PAimage_FPGA.exe` 1,360,351 字节；PE 版本 1.14.25，产品名 “PAimage FPGA Control” | — |
| 工程内验证脚本（搬进 `tools\verify\` 后重跑） | `verify_original.py`（从无关目录运行）→ `ORIGINAL UNTOUCHED`，退出码 0；`run_harness.cmd` → 退出码 0，四套 `PASS 2275 checks`，`REGRESSION PASSED`；`real_run.ps1` → 退出码 0，标题正确，参数文件未变 | `harness_inproject.log` + 屏幕输出 |

### 17.2 复现命令（Git Bash）

```
# 1) 重建 + 部署 + 自检（引擎 + 界面层），期望退出码 0 和两行 PASS
cmd.exe //c "D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\fpga_control\build.cmd -Test"

# 2) 引擎四工具链回归（数分钟），期望四行 PASS 2275 checks、末行 REGRESSION PASSED、退出码 0
cmd.exe //c "D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\fpga_control\tools\verify\run_harness.cmd D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\src"

# 3) 原件核验（任意目录），期望末行 ORIGINAL UNTOUCHED、退出码 0
python -I "D:/ZcodeWorkSpace/PAERealTimeImaging/上位机_副本/fpga_control/tools/verify/verify_original.py"

# 4) 真实启动/关闭（会短暂弹出窗口，不碰 FPGA）
powershell -NoProfile -ExecutionPolicy Bypass -File "D:/ZcodeWorkSpace/PAERealTimeImaging/上位机_副本/fpga_control/tools/verify/real_run.ps1" \
  -Exe "D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本\fpga_control\bin\PAimage_FPGA.exe" \
  -Ini "C:\Users\yyps\AppData\Local\PAimage_FPGA\fpga_axes_v7.ini"

# 5) 截图（演示参数 / 真实参数的副本；--ini 只读不写）
cd <临时目录>
PAimage_FPGA.exe --screenshot <前缀>
PAimage_FPGA.exe --screenshot <前缀> --ini <fpga_axes_v7.ini 的副本>
```

看日志：命令行输出是 GBK/UTF-8 混排，直接 `cat` 中文会乱码；用 Python 先按 UTF-8、失败再按 GBK 解码。
命令 2–4 用的脚本和存证都在工程的 `tools\verify\` 里（§20.1），不依赖任何临时目录。

## 18. 踩过的坑（按发生顺序）

**工具与流程**

1. **钩子拦截 `sed -i`** 写源码 → 只用 Edit/Write。
2. **同一批 Edit 重复发了两次**，其中一段错误的 `new_string` 被写进 `MainWindow.cpp`（涨到 1335 行），
   `RunStatusPage.h/.cpp` 也出现重复行 → 整文件重写 `MainWindow.cpp`、手工去重。
   之后的规定：一批编辑只发一次；同文件多处修改放同一批；改完立刻复核。
3. **`cmd.exe` 嵌套引号**报“文件名、目录名或卷标语法不正确” → 把调用写成 `.cmd` 文件（`run_harness.cmd`）再调。
4. **日志乱码**（`fold`/`cat` 把 UTF-8 搅乱）→ 用 Python `TextIOWrapper` 按 UTF-8 输出。

**构建**

5. **MinGW 汇编器**在中文路径下 “can't create … .obj” → 转发编译单元 `core_engine.cpp`。
6. **`moc` 在任何非 ASCII 绝对路径下** “Cannot create …”（相对路径可以）→ 经 ASCII 联接构建（§16）。
7. `resources.qrc` 写的是 `icons/app.ico`，实际文件在 `resources\app.ico` → qrc 用 alias `icons/app.ico`。
8. 宿主树头文件的告警淹没有用信息 → 宿主 include 目录设为 `SYSTEM`。
9. 直接运行 exe 得到**退出码 127**：PATH 里没有 `Tools\mingw1310_64\bin`。部署目录里有运行库，双击不受影响；命令行自检走 `build.cmd -Test`。

**编译与运行**

10. `QPen(QRgb, int)` 重载歧义 → `QPen(QColor(kGrid), 1)`；若干缺 include（`QPushButton` `QCheckBox` `ChannelTable`）；
    `auto*` 用于 lambda 错误 → `auto`；删掉没用的 `get32` / `pixelOf`。
11. **`near` 是 `windows.h` 的宏**，不能当变量名 → 改名 `closeTo`。
12. **`ChannelTable::isEnabled(int)` 遮住了 `QObject::isEnabled()`** → 改名 `channelEnabled(int)`。
13. `FormScope`（测试用的作用域守卫）缺 `operator*` → 补上。
14. **自检段错误**：`edit(*form, 43)` 返回空指针，因为 `m_distance` `m_rotationDegrees` `m_movePulses[0/1]` 没设 objectName
    → 补 `help65/66/67/68` 并加空指针保护。**新增控件必须设 objectName。**
15. **模拟固件按回复次数自动完成**，流程对不上 → 改成显式的 `std::atomic<bool> finished`。

**测试期望（顺带说明引擎语义）**

16. 断言写错若干：`translationByDistance` 误写成 `translationByAngle`；“仅基准”还要取消 Q（`channelEnable4`）；
    切回总览后选中行是 10 不是 13；可见性要用 `isVisibleTo(parent)`；`help73/74` 只在分组模式存在（先 `engine.saveSettings(demo)`）；
    冻结检查看 mux 而不是 perPeriod；失败数按 `"FAIL: "` 计数。

**截图发现的界面问题（自检全过但图不对——所以截图必须看）**

17. **通道表根本没加进布局**（缺一行 `layout->addWidget(m_table)`）。
18. **数值整体错一列**（落在 2/3/4，应在 3/4/5）。
19. **左栏被截断**：面板宽度 352 → 400；根因都是不可换行的宽行（下拉框 215 px、角色表头 169+161、复选框行 226、步数行 205）。
    逐个压窄；加了断言“参数页宽度 ≤ 视口宽度”。QLabel 对中文本来就能换行，不是它的问题（做过探针 `probe\wrap`）。
20. **时序页工具栏的“显示”下拉顶到窗口边** → 把显示模式挪到标题行；加了断言“1100×700 下工具栏不溢出”。

**最后一轮（12-19 上午）**

21. **轮询打断编辑**：250 ms 一次全量 `setText` / `setForeground` / `setPlainText` 会打断正在编辑的频率单元格，
    并清掉详情框里的选区 → 全部改成“比较后变了才写”。期间发现引擎文本用 `\r\n`、`toPlainText()` 用 `\n`，
    “忽略距今时间”的比较还得归一化换行。加了 3 条自检（文本不变、选区保留、表格无 `dataChanged`）。

**清理**

22. 我手建过一个临时联接 `%TEMP%\pa_fpga_work\host`，已用 `cmd //c rmdir` 删除（先确认 `LinkType` 是 Junction）。
    `fpga_control\build\` 是普通目录，删了两次：干净重建前一次，验证通过后又一次。

**交接整理（12-19，最终汇报之后）**

23. **安全扫描钩子拦下 `verify_original.py`**，报“路径穿越：未校验的路径含 ../”。被拦的其实是用 `sys.argv` 给出的路径去 `open()`
    记录文件的那两行（我一开始数错了行号，白改了三版）。钩子按“未受信来源 → 文件打开”的数据流判定，校验写在被调函数里它不认。
    最终写法：不收命令行参数，记录文件固定在脚本旁边；所有被打开的文件都来自 `os.walk` 枚举并先做目录包含检查。
24. **验证证据只放在 `%TEMP%` 里是隐患**（临时目录会被清理，清掉后就再也无法证明原件没动）。
    已把存证和脚本放进工程 `fpga_control\tools\verify\`（§20.1），并从新位置重跑确认可用。

## 19. 修改指南与可能的后续任务

### 19.1 代码约定

- **Qt 层**（本次新写）：英文注释、密度适中；界面文字一律 `QStringLiteral("中文")`；成员 `m_` 前缀，常量 `k` 前缀；
  objectName 见 §14；引擎边界用 `std::wstring`，在 `ControlEngine.cpp` 里转换。
- **引擎**（原有）：原作者的密集单行风格（`if(x)stmt;stmt;`）。**不要重排版**；除非用户要求，只做新增式修改，
  并用“自检数不变”证明没改变行为。
- **文档**：`README.md` 给使用者，`HANDOFF.md` 给交接。验证数字变了要同步改（现在是 2275 / 271）。

### 19.2 改引擎时的安全网

1. 改前跑一遍基线（§17 命令 2），记下四套结果。
2. 改后重跑；自检数应保持 2275（除非你有意增删测试）。
3. 再跑 `build.cmd -Test` 确认界面层不受影响。
4. 收尾跑原件核验。

### 19.3 常见改动的切入点

| 要做的事 | 动哪里 |
| --- | --- |
| **加一个参数** | 引擎：`Settings`（`fpga_control.h`）、INI 读写（`fpga_control.cpp` 的 `load` / `save`）、编译（`fpga_sync.inl` 等）。Qt：`FpgaControls.h` 加 `help::k…` 编号 → `fpga_help.inl` 加提示文字（两个前端共用）→ `ParameterForm.cpp` 加行并设 objectName → `build()` 读回 → `demoSettings()` → 自检。 |
| **改状态文字 / 提示** | 都在引擎的 `fpga_help.inl` / `updateStatus(...)`；Qt 不自己编句子 |
| **放宽“停止未确认”** | 引擎 `fpga_panel.inl` 的 `closeStandalonePanel()`（约 635 行）和 `halt()`；只改 `standaloneMode` 分支，PAimage 路径不变；同步改 `tests\fpga_standalone_tests.inl` 和 `UiSelfTest.cpp` 里“拒绝关闭”的断言。先问清用户范围 |
| **改样式** | `resources\styles.qss`（深色：背景 `#1E1E1E` `#222222`，面板 `#2A2A2A`，边框 `#3C3C3C`，文字 `#E0E0E0`，次要 `#888888`，强调 `#0078D4`，计算值 `#58A6FF`，危险 `#D13438`）和 `tools\make_icons.py`。权威是用户那张截图；需要时请用户再发一次，或运行参考程序 `PAimageReceiverDiagnostics.exe` |
| **加界面自检** | 在对应的 `check…` 函数里加 `c.expect`；涉及流程的放 `checkWindow`；版面类断言写成“几何关系”而不是像素快照 |
| **窗口标题带实际模式** | `MainWindow.cpp` 第 66 行附近，后缀现在是固定文字 |

### 19.4 可能被交代的后续任务

1. **真机联调**（最可能）：接上 FPGA，按 §2 顺序跑；出问题先看底部“运行日志”和“运行状态”页；
   引擎状态机的语义见 §11.2 和 §15.2。联调时参数文件是用户真实的那个，提醒用户先备份。
2. **放宽停止未确认**：见上表，先确认范围。
3. **PAimage 重新编译验证**：需要带 CUDA / vcpkg 的构建环境；本次没做成是因为本机依赖不全。
4. **git 化**：`上位机_副本` 里 `git init`；建议忽略 `fpga_control/build*/`、`fpga_control/bin/`（或按用户意愿纳入）、`.mimosa/`。
5. **并回原件**：按 §6，由用户决定时机。
6. **清理死代码** `runStandalone()`：没人调用；留着无害，删不删听用户的。
7. **MSVC 版 Qt 构建**：`CMakeLists.txt` 对 MSVC 不需要联接；本机没有该套件，未验证。
8. **补一条界面自检**：“空闲且无设备时点停止 → 停止未确认 → 关闭被拒”。现在只有运行中丢 STOP 的那一条。

### 19.5 给接手 agent 的提醒

- 先读 §8–§10，再动手；用户已听过一次总汇报（§10.4），不要重复。
- 改完必须过三关：`build.cmd -Test`、（动了引擎时）四工具链回归、原件核验。
- 截图要亲眼看：自检通过不代表版面对（§18 第 17–20 条）。
- 任何长任务开跑前更新本文的 §10 和 §17。

## 20. 验证工具、临时工作区、清理、文档维护

### 20.1 验证工具与原件存证（在工程里，持久）

`fpga_control\tools\verify\`，不参与 Qt 工程的构建：

| 文件 | 作用 |
| --- | --- |
| `original_listing_before.tsv` | 开工前原件的全量清单（131 行：相对路径、大小、修改时间） |
| `original_hashes_before.txt` | 开工前原件 107 个源码的 SHA-256 |
| `verify_original.py` | 用上面两份存证核对原件，并列出副本的改动；退出码 0 = `ORIGINAL UNTOUCHED`。不收参数，记录文件固定在脚本旁边 |
| `harness.cpp` | 引擎自检的入口：调 `fpga::selfTest()` 并打印报告（退出码 0 通过、2 失败） |
| `build_msvc.cmd` / `build_mingw.cmd` | 用 MSVC / Qt 自带的 MinGW 把 harness 和 `src\fpga_control.cpp` 编成 `fpga_selftest_msvc.exe` / `fpga_selftest_mingw.exe` |
| `run_harness.cmd <宿主树>\src` | 四套（两工具链 × Release/Debug）一起跑；产物在 `%TEMP%\paimage_fpga_verify\`；全部构建成功且每份报告以 `PASS` 开头才返回 0 |
| `real_run.ps1 -Exe <exe> -Ini <ini>` | 真实启动部署后的程序、像点标题栏 × 一样关闭，确认退出码 0、参数文件未变 |

`build_msvc.cmd` 里的 `vcvars64.bat` 路径和 `build_mingw.cmd` 里的 `QT_DIR` 是本机的，换机器要改。
给这个目录新增脚本时注意：安全扫描钩子会把“命令行参数 → `open()`”判成路径穿越（§18 第 23 条）。

### 20.2 临时工作区 `C:\Users\yyps\AppData\Local\Temp\pa_fpga_work\`（历史，非交付物）

```
baseline\                 回归 harness：harness.cpp、build_msvc.cmd、build_mingw.cmd、out_*_final_*（四套产物）
logs\                     各阶段日志（最新：build_clean.log、harness_final.log）
shots\                    截图 v2_demo_*.png、v2_real_*.png；crops2\ 放大裁切
probe\wrap\               早期 QLabel 换行探针
scripts\                  real_run.ps1、run_harness.cmd、verify_original.py
original_listing_before.tsv、original_hashes_before.txt   开工前对原件的存证（持久副本在 tools\verify\）
ini_copy\                 用户 INI 的只读副本
```

现在可以整个删除：存证和脚本的持久副本已在 `tools\verify\`（§20.1）。

### 20.3 其它留在机器上的东西

| 东西 | 处理 |
| --- | --- |
| `%TEMP%\paimage_fpga_host`（联接 → 副本目录） | **保留**，`build.cmd` 复用；要删只用 `rmdir` |
| `%TEMP%\paimage_fpga_test\` | 自检的工作目录，可删 |
| `%TEMP%\paimage_fpga_verify\` | 引擎回归的产物（四套 exe 和报告），可删 |
| `%TEMP%\PAimage_FPGA_sandbox_<pid>\` | 沙箱，正常会自删 |
| 副本里的 `.mimosa\`（根、`src\`、`fpga_control\`、`fpga_control\src\`） | 安全扫描钩子的会话状态（留底的源码副本），不是工程文件；可删，建议留给钩子 |
| `fpga_control\build\` | 目前**不存在**（干净重建验证后删除）；下次 `build.cmd` 会重建 |

### 20.4 路径速查

| 用途 | 路径 |
| --- | --- |
| 原件（只读） | `Z:\scz\正点原子\上位机` |
| 副本 | `D:\ZcodeWorkSpace\PAERealTimeImaging\上位机_副本` |
| Qt 工程 | `…\上位机_副本\fpga_control` |
| 部署结果 | `…\fpga_control\bin` |
| 共享参数文件 | `%LOCALAPPDATA%\PAimage_FPGA\fpga_axes_v7.ini` |
| 用户当前参数 | COM9；分组手动周期（电机 1/2/3、DAQ = 40/20/20/20 Hz，Q 20 Hz，Q 相对 Clock 延迟 160 μs，每周期 STEP 数 1，每截面 4000 步，总行程 2500 μm，DAQ 4000 次/截面） |
| Qt 套件 | `D:\Qt\Qt6.8.0\6.8.0\mingw_64`；工具 `D:\Qt\Qt6.8.0\Tools\` |
| 风格参考程序 | `D:\zzx\data\realtimeImaging\PAERealTimeImaging_fa16bc8_20261216\bin\PAimageReceiverDiagnostics.exe`（以用户截图为准） |
| 会话环境 | Windows x64，Git Bash；工作目录不是 git 仓库；`.cmd` 用 `cmd.exe //c "…"` 调用 |

### 20.5 本文档的维护约定

- 每轮工作结束、以及任何长任务开跑前，更新：头部“更新”日期、§10（现状）、§17.1（证据），必要时 §9.3（时间线）、§18（新坑）。
- 验证数字（现在是引擎 2275、界面 271）必须与 `README.md` 一致。
- 只写核对过的事实；推测要标“推测”。
