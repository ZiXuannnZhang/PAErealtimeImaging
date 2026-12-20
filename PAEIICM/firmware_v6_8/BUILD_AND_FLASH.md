# PAF8 v6.8 构建与 SD 启动

## 直接拷贝到 Vivado 2020.2 Windows x64 机器

完整复制本目录（含 `build/host_interop/Release/host_interop.exe` 和同目录的 `host_interop.sha256`），或解压 `build/PAF8_v6_8_Windows.zip`。进入解压出的 `firmware_v6_8`。使用可写的 ASCII 临时目录，预留仿真和实现空间。目标机需要 Vivado 2020.2 的 Zynq-7000 器件支持、XSim 和 bootgen。默认安装路径如下，非默认路径修改参数。

```powershell
.\scripts\test_host_interop.ps1
.\scripts\run_all.ps1 -VivadoBin 'C:\Xilinx\Vivado\2020.2\bin'
```

第一行只运行离线工具自测。第二行依次执行全部 RTL 仿真、综合与实现、布线后功能仿真和启动镜像生成。任一阶段报错即停止。成功后取 `persistent/BOOT.bin`。不自动操作硬件。安装 Node.js 时还会自动执行独立分区校验，未安装时保留镜像并提示待校验。

## 从 Git 源码构建或重新打包

Git 只跟踪源码、脚本、约束、说明及 FSBL。首次从源码构建，使用支持 C++17 的 x64 MSVC 开发者终端或将 MinGW-w64 g++.exe 加入 PATH。可显式指定编译器。已测试 MinGW-w64 GCC 13.1。无需 Qt、旧上位机、旧配置或网络盘。

```powershell
.\scripts\build_host_interop.ps1
.\scripts\package.ps1
```

构建入口也可传 `-Compiler 'D:\mingw64\bin\g++.exe'`。打包脚本先自测再创建 ZIP。仿真和自测入口自动比对源码、构建脚本与 EXE 的 SHA-256，缺失或不匹配才重建。若目标机没有编译器，在开发机重新生成 ZIP，避免仅复制 Git 跟踪文件或转码源码。

## 分步执行与验收

1. **RTL 与协议**　`.\scripts\run_checks.ps1` 运行 mux、aux、buzzer、core、nested、sync、uart、laser_frequency_audit，检查各自 PASS 和 UART 回包，最终要求 `PAF8_SIMULATION_PASS`。结果位于 `verification/simulation`，包括 HEX、日志和 laser_edges.csv。`-Standalone` 沿用旧入口，仅跑前四项，不能代替全套。
2. **综合、实现与网表**　`.\scripts\run_checks.ps1 -Build` 要求 `PAF8_IMPLEMENTATION_PASS`。核实 xc7z010clg400-1、时序、DRC 与 `release/pins.rpt`。外部 `pulse_out[0..7]`、`motor_dir[0..2]` 应为 DRIVE 16 mA、SLEW SLOW，其余板载输出 8 mA。检查 `release/paf8_v6_8.bit`、路由 DCP 和 build_inputs.json。执行 `.\scripts\run_gate_check.ps1`，要求 `PAF8_GATE_PASS`，检查 `verification/gate`。这里做布线后功能仿真，时序以实现报告为准。
3. **启动镜像**　`.\scripts\build_boot.ps1` 核对 FSBL、构建输入、bit 和 DCP 哈希再调用 bootgen，要求 `PAF8_BOOT_GENERATED_NOT_PROGRAMMED`。执行 `node scripts/verify_boot_image.cjs`，核对 `BOOT_IMAGE_VERIFY_PASS` 并记录哈希。

## 向量来源与边界

`host_interop/` 保留原多轴测试的编译逻辑和按动作展开的独立参考模型。导出 55 组 nested、164 组 sync、UART 以及 3 组固定激光专项数据。专项在 50 MHz 下观察长任务前 45 ms，另两组缩短行程并检查完整 DONE、平移、回程和旋转，最后一组加入 200 Hz 激光。这里验证 RTL 波形，不调用旧界面。初始与故障恢复 CAPS 必须完全匹配 PAF8 6.8、50 MHz、映射 1、8 路脉冲、3 路方向和 flags FF。自测的合成回包不会写入仿真目录。

## SD 卡更新

断电取卡，备份原 BOOT.bin，在 FAT 启动分区根目录替换为 persistent/BOOT.bin，读回比对 SHA-256，安全弹出。选择 SD 启动，先隔离负载，上电查 CAPS 6.8，验证 STOP、极性和首帧后再接负载。异常时断电恢复备份。

## v2.4 验收补充

用完整 run_checks.ps1 检查 tb_paf8_buzzer 的 90 拍声宽、6000 拍提醒、切换取消和同拍报警，以及 tb_paf8_core 的 0x27 正反例、CONFIG/STOP 保持和无电机校验。烧卡后在运行中切换模式，核对输出连续、停止立即执行、普通音静默、STOPPED 两声与 ERROR 三声，每声 30 ms。
