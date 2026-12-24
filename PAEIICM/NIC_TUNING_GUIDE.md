# Realtek USB 10GbE 与 Realtek PCIe 10GbE 采集调优指南

> **归档日期**：2026-12-19（实机联调确认无启动段丢包后的稳定配置）
> **配套一键脚本**：[`tools/tune_realtek_10gbe.ps1`](tools/tune_realtek_10gbe.ps1)
> **历史实测场景**：笔记本 + 外接 Realtek USB 10GbE 网卡对接 MC410T 采集卡（与 `PAimage_FPGA.exe`、`PAimageReceiverDiagnostics.exe` 联调）

---

## 一、坑点复盘：启动段丢包（前几秒丢触发 / 丢 UDP 包）

### 1. 故障现象
- 控制端（`PAimage_FPGA.exe`）与采集端（`PAimageReceiverDiagnostics.exe`）联调时，**仅在开始采集后的前几秒**出现丢几个触发及数量不定的 UDP 包，几秒后恢复正常。
- 测试采集卡为千兆网口，实测数据量远低于千兆带宽，容易误判为控制端起始时序异常或采集端软件 Bug，且常规软硬件 A/B 测难以直接看出差异。

### 2. 根本原因
外接 USB 万兆网卡在 Windows 笔记本默认配置下叠加了两类问题：
1. **多层省电 / 空闲休眠导致的冷启动唤醒延迟**：
   - 网卡驱动默认开启 `*EEE`（节能乙太网路）、`Idle Power Saving`、`Gigabit Lite`、`ARP/NS 减负`及多种唤醒项；
   - Windows 平衡电源计划默认开启 **USB 选择性暂停**（AC / DC 均为 `0x1`）；
   - 设备管理器中该网卡上游的 **USB 3.0 Root Hub** 与 **Intel Thunderbolt xHCI 主控**默认允许系统关闭电源以节约电量。
   - 待机几秒后 USB/PHY 进入低功耗态，采集开始瞬间第一波突发 UDP 到来时的唤醒过程直接引发头几秒丢包。
2. **默认 USB 接收队列与缓冲区偏小**：
   - 驱动默认 `ReceiveBufferLen = 37`（上限 `256`）、`Receive URBs = 6`（上限 `64`），面对启动瞬间突发 UDP 包缓冲余量不足。

### 3. 避坑要点（换机 / 换 USB 口 / 升级驱动时必查）
- **不要强制锁千兆速率**：`连接速度和双工模式`（`*SpeedDuplex`）必须保持 **`自动侦测`**（1000BASE-T 标准依赖自动协商，强锁 1 Gbps 反而易协商异常）。
- **不要随意开启巨型帧**：采集卡发送标准以太网帧，`巨型帧`（`*JumboPacket`）保持 **`关闭 (1514)`**。
- **不能只改网卡高级属性**：必须同步关闭 **Windows 电源计划 USB 选择性暂停**，并检查网卡及 USB 父链的设备节能，脚本不会调整 PCI 主控。
- **换插笔记本其他 USB/雷电口、重装驱动或换电脑后**：网卡实例号和上游 USB 链路会变化，上述选项很可能恢复默认，务必重新跑一遍调优脚本并核对配置单。

---

## 二、审计与调优

在本指南所在目录执行。先用普通终端审计，核对接口索引、型号、PnP ID、IPv4、链路速率和 `-AllProperties` 返回的全部高级属性（含隐藏项和合法值）。审计只写日志，默认路径为 `$env:TEMP\realtek_10gbe_tune.log`，可用 `-LogPath` 指定。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ".\tools\tune_realtek_10gbe.ps1" -TargetIPv4 192.168.0.1 -AuditOnly
powershell -NoProfile -ExecutionPolicy Bypass -File ".\tools\tune_realtek_10gbe.ps1" -AdapterName "以太网 3" -AuditOnly
```

名称按字面相等匹配，优先于 IP，不展开通配符。未指定时只筛选 Realtek USB 10GbE 或 Realtek PCIe 10GbE。按接口索引去重后，多个候选中只接受唯一绑定默认采集 IP 的网卡。自动写入要求绑定 `192.168.0.1`，可用 `-DefaultCaptureIPv4` 更改。显式指定名称或 IP 可选择其他地址。

核对目标后，在管理员终端执行以下命令。目标网卡会重启一次，连接会短暂中断。默认保留流控并回读，排查反压时可追加 `-DisableFlowControl`。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ".\tools\tune_realtek_10gbe.ps1" -TargetIPv4 192.168.0.1
```

**powercfg 会修改整个当前 Windows 电源计划的交流和电池设置，影响范围不限于选中的网卡。** USB 关闭选择性暂停，设备节能设置沿 USB 父链处理，遇首个非 USB 节点停止。PCIe 关闭链路状态电源管理，设备节能仅处理网卡自身，不遍历桥或根复合体。

脚本只设置驱动声明支持的值。PCIe 收发缓冲区上限各为 2048，RSS 队列上限为 4，取上限内最大合法值。范围未知时记录 `SKIP`。不修改速率、双工或巨型帧。重启后核对目标值并检查日志中的 `FAIL`。

| 退出码 | 含义 |
| --- | --- |
| 0 | 审计或调优成功 |
| 1 | 查询、设置、重启、电源操作或回读失败 |
| 2 | 无匹配，包括未命中的字面名称 |
| 3 | 多个候选，无法唯一选定 |
| 4 | 型号或总线不支持 |
| 5 | 写入需要管理员权限 |
| 6 | 自动选择的网卡未绑定默认采集 IP，请显式指定目标 |

---

## 三、USB 历史配置单，含旧版手动或脚本设置（2026-12-19 实机回读）

### 1. 网卡与驱动基本信息

| 字段 | 实测值 |
| --- | --- |
| 适配器名称 | `以太网 3` |
| 设备描述 | `Realtek USB 10GbE Family Controller` |
| 链路状态 / 协商速率 | `Up` / `1 Gbps`（对接千兆口测试采集卡） |
| IPv4 地址 | `192.168.0.1/24`（`Manual` 静态配置） |
| MAC 地址 | `1C-86-0B-3C-AE-18` |
| PnP Device ID | `USB\VID_0BDA&PID_815A\00031C860B3CAE18` |
| 驱动提供方 / 版本 / 日期 | `Realtek` / `11.19.410.2025` / `2025-04-10` |

### 2. 本次关键调优项（改动前 → 改动后）

| 类别 | 显示名称 | RegistryKeyword | 改动前 | 改动后（当前） | 允许范围 / 说明 |
| --- | --- | --- | --- | --- | --- |
| **缓冲与队列** | 接收缓冲区 | `ReceiveBufferLen` | `37` | **`256`** | `1..256`（已拉满） |
| | 传送缓冲区 | `TransmitBufferLen` | `37` | **`256`** | `1..256`（已拉满） |
| | Receive URBs | `PendingReceives` | `6` | **`64`** | `1..64`（已拉满） |
| | Transmit URBs | `PendingTransmits` | `3` | **`64`** | `1..64`（已拉满） |
| **节能与休眠** | 节能乙太网路 | `*EEE` | `1`（开启） | **`0`（关闭）** | 消除 802.3az LPI 唤醒延迟 |
| | Idle Power Saving | `EnableExtraPowerSaving` | `1`（开启） | **`0`（关闭）** | 消除 USB 空闲省电挂起 |
| | idle power down restriction | `*IdleRestriction` | `0`（No Restriction） | **`1`（Only idle when user is not present）** | 禁止使用中空闲降功耗 |
| | Gigabit Lite | `GigaLite` | `1`（开启） | **`0`（关闭）** | 避免 Realtek 专有降速节能 |
| | 网络唤醒和关机连接速度 | `WolShutdownLinkSpeed` | `0`（10 Mbps 优先） | **`2`（不降速）** | 避免空闲/休眠触发降速协商 |
| **减负与唤醒** | ARP 减负 | `*PMARPOffload` | `1`（开启） | **`0`（关闭）** | 关省电协同减负 |
| | NS 减负 | `*PMNSOffload` | `1`（开启） | **`0`（关闭）** | 关省电协同减负 |
| | 魔术封包唤醒 | `*WakeOnMagicPacket` | `1`（开启） | **`0`（关闭）** | 关唤醒 |
| | 样式比对唤醒 | `*WakeOnPattern` | `1`（开启） | **`0`（关闭）** | 关唤醒 |
| | Wake on link change | `WakeOnLinkChange` | `1`（开启） | **`0`（关闭）** | 关链路变化唤醒 |
| | Recv Segment Coalescing (IPv4) | `*RscIPv4` | `1`（开启） | **`0`（关闭）** | 减少合并缓冲干扰 |
| | Recv Segment Coalescing (IPv6) | `*RscIPv6` | `1`（开启） | **`0`（关闭）** | 减少合并缓冲干扰 |

### 3. Windows 电源计划与上游 USB 设备树设置

| 项目 | 配置内容 | 改动前 | 改动后（当前） |
| --- | --- | --- | --- |
| 当前电源计划 | `381b4222-f694-41f0-9685-ff5bb260df2e`（平衡） | 平衡 | 平衡 |
| USB 选择性暂停（交流 AC） | 子组 `2a737441-...` / 项 `48e6b7a6-...` | `0x00000001`（已启用） | **`0x00000000`（已禁用）** |
| USB 选择性暂停（直流 DC） | 子组 `2a737441-...` / 项 `48e6b7a6-...` | `0x00000001`（已启用） | **`0x00000000`（已禁用）** |
| 上游 USB 3.0 Root Hub 节能 | `USB\ROOT_HUB30\7&7644576&0&0_0`（`MSPower_DeviceEnable`） | `True` | **`False`** |
| 上游 Thunderbolt xHCI 主控节能 | `PCI\VEN_8086&DEV_1138&SUBSYS_00000000&REV_00\6&1c638ddd&1&001000D0_0`（`MSPower_DeviceEnable`） | `True` | **`False`** |

### 4. 全量高级属性快照（全部 38 项）

| DisplayName | RegistryKeyword | DisplayValue | RegistryValue | 备注 |
| --- | --- | --- | --- | --- |
| Adaptive Link Speed | `EnableAdaptiveLinkCap` | 关闭 | `0` | 原默认已关闭 |
| Advanced EEE | `AdvancedEEE` | 关闭 | `0` | 原默认已关闭 |
| ARP 减负 | `*PMARPOffload` | 关闭 | `0` | 本次关闭 |
| Battery Mode Link Speed | `BatteryModeLinkSpeed` | 不降速 | `0` | 原默认不降速 |
| EEE Max Support Speed | `EEEMaxSupportSpeed` | 1.0 Gbps 全双工 | `1000` | `*EEE=0` 时不生效 |
| Gigabit Lite | `GigaLite` | 关闭 | `0` | 本次关闭 |
| idle power down restriction | `*IdleRestriction` | Only idle when user is not present | `1` | 本次修改 |
| Idle Power Saving | `EnableExtraPowerSaving` | 关闭 | `0` | 本次关闭 |
| IPv4 硬件校验和 | `*IPChecksumOffloadIPv4` | Rx & Tx 开启 | `3` | 保持默认 |
| Mask WakeUp Event Timer | `MaskTimer` | 0 second | `0` | 保持默认 |
| Miscellaneous Transfer Settings | `EnableExtraTransmissionParm` | 开启 | `1` | 保持默认 |
| NS 减负 | `*PMNSOffload` | 关闭 | `0` | 本次关闭 |
| Receive URBs | `PendingReceives` | 64 | `64` | 本次拉满（原 6） |
| Recv Segment Coalescing (IPv4) | `*RscIPv4` | 关闭 | `0` | 本次关闭 |
| Recv Segment Coalescing (IPv6) | `*RscIPv6` | 关闭 | `0` | 本次关闭 |
| TCP 硬件校验和 (IPv4) | `*TCPChecksumOffloadIPv4` | Rx & Tx 开启 | `3` | 保持默认 |
| TCP 硬件校验和 (IPv6) | `*TCPChecksumOffloadIPv6` | Rx & Tx 开启 | `3` | 保持默认 |
| Transmit URBs | `PendingTransmits` | 64 | `64` | 本次拉满（原 3） |
| UDP 硬件校验和 (IPv4) | `*UDPChecksumOffloadIPv4` | Rx & Tx 开启 | `3` | 保持默认 |
| UDP 硬件校验和 (IPv6) | `*UDPChecksumOffloadIPv6` | Rx & Tx 开启 | `3` | 保持默认 |
| VLAN ID | `RegVlanID` | （空） | （空） | 保持默认 |
| Wake on link change | `WakeOnLinkChange` | 关闭 | `0` | 本次关闭 |
| 传送缓冲区 | `TransmitBufferLen` | 256 | `256` | 本次拉满（原 37） |
| 大量传送减负 v2 (IPv4) | `*LsoV2IPv4` | 开启 | `1` | 保持默认 |
| 大量传送减负 v2 (IPv6) | `*LsoV2IPv6` | 开启 | `1` | 保持默认 |
| 环保节能 | `EnableGreenEthernet` | 关闭 | `0` | 原默认已关闭 |
| 接收端调整 | `*RSS` | 开启 | `1` | 保持开启 |
| 接收端调整最大伫列 | `*NumRssQueues` | 4个伫列 | `4` | 已是上限 |
| 接收缓冲区 | `ReceiveBufferLen` | 256 | `256` | 本次拉满（原 37） |
| 节能乙太网路 | `*EEE` | 关闭 | `0` | 本次关闭 |
| 巨型帧 | `*JumboPacket` | 关闭 | `1514` | **保持关闭** |
| 连接速度和双工模式 | `*SpeedDuplex` | 自动侦测 | `0` | **保持自动侦测** |
| 流控制 | `*FlowControl` | Rx & Tx 开启 | `3` | 保持开启 |
| 魔术封包唤醒 | `*WakeOnMagicPacket` | 关闭 | `0` | 本次关闭 |
| 网络地址 | `NetworkAddress` | （空） | （空） | 保持默认 |
| 网络唤醒和关机连接速度 | `WolShutdownLinkSpeed` | 不降速 | `2` | 本次修改 |
| 样式比对唤醒 | `*WakeOnPattern` | 关闭 | `0` | 本次关闭 |
| 优先级和VLAN | `*PriorityVLANTag` | 优先级和VLAN 开启 | `3` | 保持默认 |
