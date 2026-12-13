# muyu ARM64 串口与无线适配记录

`1.0.0.2` 提供两个独立的 SerCx2 手动诊断包。两个端口都只读取 GCC 和 TLMM，必须由外部所有者维持已有时钟和复用。串口引擎本身仍会进行 PIO 初始化和收发。尚未在平板上验证中断、收发、挂起恢复或蓝牙握手。构建脚本只输出本地文件，不安装驱动。请保持手动加载。

| 包 | ACPI 枚举 | 资源 | 集成条件 |
| --- | --- | --- | --- |
| `muyuuart5` | 已有 `URT5`，`ACPI\QCOM0616\5` | `0x00A94000`，长度 `0x4000`，GSI 390，GPIO 22/23 | 单独手动验证。先确认调试器及固件均已释放 UART5 |
| `muyuuart10` | 主 DSDT 中的 `UR10`，`ACPI\MYUU0010\a` | `0x00888000`，长度 `0x4000`，GSI 616，GPIO 40–43 | 先核实外部供电、时钟与管脚所有者。只提供串口总线，不注册 COM 接口或蓝牙功能设备 |

`MYUU0010` 是此板 UART10 的硬件 ID。主 DSDT 已包含 `\_SB.UR10`。不要重复安装早期 `radio.asl` 片段，也不要让第二个设备同时占用串口的 MMIO 和中断。原厂 UART10 的 GPIO 43 还是唤醒源，当前驱动只支持常规 GIC 中断，未声明唤醒。

## 可复现构建

从仓库根目录运行。依赖本地 LLVM、Visual Studio C++ 链接器、ARM64 WDK 10.0.26100.0、SDK 和 `uke-woa-repository` 快照 `7051f4a6`。

```powershell
$bin = (Get-Item .tools\llvm-*\clang*\bin\clang-cl.exe | Select-Object -Last 1).DirectoryName
.\tools\build_muyu_radio.ps1 -LlvmBin $bin -Wdk .wdk\c -Reference pe-work\uke-ref -OutDir pe-work\radio\safe
.\pe-work\radio\verify_safe.ps1 -CheckOnly
```

默认输出 `pe-work/radio/safe`，不提供 `-SignThumbprint` 时只生成未签名的驱动和目录文件。`pe-work/radio/verify_safe.ps1` 可一次完成未签名构建和验证。`-CheckOnly` 复核现有包，重新生成模拟程序、`safe/verify.log` 和 `safe/SHA256SUMS`。不需要挂载 WIM、接入设备或访问证书存储。`verify.ps1` 默认转入此流程。显式 `verify.ps1 -Sign` 是另一个使用本机测试证书和 PE 副本的集成流程，输出到 `signed`，此次未执行。

`pe-work/radio/safe/drivers/muyuuart5` 和 `pe-work/radio/safe/drivers/muyuuart10` 各含 INF、SYS、CAT 和上游 MIT 许可。签名前可用 `safe/SHA256SUMS` 核对八个文件。需要嵌入签名时，先签 SYS，重新运行 Inf2Cat，再签 CAT。旧的 `pe-work/radio/drivers/` 不参与构建。脚本固定校验上游源码与许可的 SHA256，复用 FIFO、行配置、SerCx2 和 PIO 回调。生成的 `safe/src/*.inc` 可用于审查实际编译内容。

## 资源和限制

`Resources/DTBs/muyu.dts` 中的 `qup_uart@a94000`、`qup_uart@888000` 和 `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` 中的 `uart5`、`uart10` 相互印证。原厂 GIC SPI 358、584 加 32 得到 ACPI GSI 390、616。原厂 `vendor_boot_a.img` 内的 `gcc-cliffs.ko` 和 `pinctrl-cliffs.ko` 用于复核下表。寄存器偏移相对 `0x00100000`。

| 串口 | 投票偏移 | 共享位掩码 | 独立位 | RCG | SE 状态 | wrapper 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| UART5 | `0x52008` | `0x003C0000` | 27 | `0x18500` | `0x184F4` | `0x23000/04/08/18` |
| UART10 | `0x52010` | `0x0000000F` | 6 | `0x1E280` | `0x1E274` | `0x23150/54/58/68` |

UART5 和 SPI4 共享物理地址 `0x00152008` 的投票字。UART5 需要 `0x083C0000`，SPI4 使用 `0x043C0000`，两者共享位 18–21。SPI4 单独切换位 26 不会使 UART5 校验失败。UART10 检查 `0x00152010` 的 `0x0000004F`。驱动在 D0 进入、失败和退出路径均不写入这些寄存器，缺少 UART 自身分支也会拒绝启动。仅串口 SE 使用可写映射，所有 GCC 和 TLMM 映射使用 `PAGE_READONLY`。

驱动在启动时检查已有投票、wrapper、分支与时钟源，在首次访问 SE 前和配置 SE 前复查投票及引脚。中断启用、禁用和 D0 退出时再次检查投票。检查是瞬时采样，无法阻止 SPI4 或其他所有者随后撤销共享时钟。手动测试期间需由外部所有者保证整个 D0 的时钟和引脚稳定，量产前仍需跨驱动仲裁。

仅接受空闲、UART 协议、可用 32 位 FIFO 的 GENI 引擎。串口使用已有时钟或 DFS 槽，波特率误差上限 1%。UART10 上限 3.2 Mbaud，编译期频率表包含 51.2 MHz 并不能保证运行时槽位存在。两组引脚均须已经使用 `func=1`。空闲 GPIO、其他复用、异常读数和受限状态均拒绝。驱动不设置或恢复引脚，不修改上下拉、驱动强度或方向。引脚复用和 GENI 空闲无法证明调试器已释放串口，必须独立确认 UART5 的所有权。

## 离线结果和实机观测

每端口验证了 32 个投票位、8192 种引脚状态、16384 种 FIFO 组合和 37 个 D0/中断模拟场景，涵盖 SPI4 独立切换、共享票消失、分支缺失、引脚改配、DMA/GSI 接管、重复释放和 D0 重入。检查了 ARM64、KMDF 1.33、SerCx 2.0、未签名 SYS/CAT、目录成员摘要以及原包和 `radio.asl` 的固定哈希。

THP15.1 的 `muyu-inventory.log` 中反复出现 `ACPI\MYUU0010\a` 和 Code 28。Windows 已枚举 UART10，尚未绑定串口驱动。THP16 的 `X:\Drivers` 包含两个手动串口包，系统中有 `SerCx2.sys`。当前缺少蓝牙客户端连接和实现固件加载、HCI 收发及电源管理的传输驱动。下一步需要由客户端用 `UartSerialBusV2` 引用 `\_SB.UR10`，并在完成芯片识别和传输验证后接入 BTHX。

先在新启动的 THP16 PE 中执行 `muyu-pe-init check`。它不会加载 UART 或切换无线电源。核对 GPIO 本次启动是否成功，再检查 `RadioPinValid` 的位 3–6 和 `BtUartMuxMask`。前者应包含 `0x078`，后者应为 `0xF`。`muyu-sensors.log` 中的 `BtEnCtl/BtEnIo` 和 `BtSwCtl/BtSwIo` 分别对应 156 和 80。与 `muyu-boot.log` 中的 `Radio Menu`、`Radio Ready` 比较。EFI 的 `GCC +10` 是十六进制偏移，UART10 需要其中的 `0x4F`。全一读数无效。原厂曾出现蓝牙 IPA 电压请求失败，未核实共享供电前保持电源操作关闭。

后续集成时先在 PE 中单独载入签名后的 UART5 包。下列命令仅供目标 PE 诊断，假设包已放入 `X:\Drivers\muyuuart5`。不能从主机运行。

```bat
drvload X:\Drivers\muyuuart5\muyuuart5.inf
pnputil /enum-devices /instanceid "ACPI\QCOM0616\5" /services /resources
reg query HKLM\SYSTEM\CurrentControlSet\Services\muyuuart5\Parameters
```

| `Stage` | 判读 |
| --- | --- |
| 1 | 检查内存和中断资源 |
| 2 | 检查 `VotesBefore`、共享和独立票、wrapper、UART 分支和时钟源 |
| 3 | 检查已有引脚复用及首次 SE 访问前的时钟票 |
| 4 | 检查 `UartHwRev`、`FifoDisable`、`DmaMode`、`GeniActive`、`GsiEvents`、`TxParam`、`RxParam` |
| 5 | 检查初始 115200 所需时钟，复查引脚、时钟票及引擎空闲。`Baud3200000Available` 单独标记高速能力 |
| 6 | 寄存器初始化已完成。还需确认 PnP Started、中断和实际收发 |

`StartStatus` 是最近一次进入 D0 的 NTSTATUS。诊断值在服务的 `Parameters` 下，按本次到达的阶段判读。尚未执行的引擎阶段可能保留上次的读数。

| 字段 | 判读 |
| --- | --- |
| `VotesRequired`、`VotesBefore`、`VotesObserved` | 所需位、首个读数和 D0 启动期间最后的读数 |
| `VotesMissing` | 缺失位掩码。`0` 表示齐全，`0xFFFFFFFF` 表示未读取或读取无效 |
| `VotesLost` | 中断启停或 D0 退出采样发现的最后一次缺票，在释放映射时记录，下次进入 D0 重置。`0` 表示未记录丢票 |
| `ClockFaultOffset`、`ClockFaultValue` | 异常 GCC 状态偏移和读数。偏移 `0xFFFFFFFF` 表示没有定位到异常分支或时钟源 |
| `PinMismatchMask`、`ProblemPin`、`PinConfig` | 从首个引脚开始按位标记不匹配，另给出首个异常 GPIO 编号和配置字。掩码 `0xFFFFFFFF` 表示未检查，`0` 表示通过 |

打开或关闭串口后检查 `UartOpenCount`、`UartIsrTotal`、`UartRxBytes`、`UartTxBytes`。判断可用性需要收发校验，单独的 PnP 状态不足。

## 无线网卡和蓝牙

- 原厂 `remoteproc-wpss@9bb00000` 明确禁用，`cnss-kiwi` 使用 PCIe RC0。主线 `wifi@0` 给出的预期 PCI ID 为 `17CB:1107`，仍需实机枚举。原厂 `modem_a.img` 目录含 `image\kiwi\amss.bin`、`amss20.bin`、`bd_o81.elf`、`bd_o81gl.elf` 和两版 `phy_ucode`。已只读核对上述文件的 FAT 链和 SHA256，未选择地区或硬件修订版，未复制固件。
- `uke-wpss` 针对 QCA6750 WPSS，`qcwlan8280.inf` 针对 `17CB:1103`。已核对独立微软候选包 `qcwlanhmt8380.inf` 的 ARM64 `17CB:1107` 通用项。原厂 Android 记录显示 `01:00.0` 成功加载 `bd_o81.elf`。同批次电压、RC0 读取计划、IORT/ITS 模板、供电和 Windows 端待验证项见 `PCIE.md`。主要引脚为 WLAN_EN 35、PERST 33、WAKE 81。
- 原厂蓝牙节点保留了 `qcom,wcn6750-bt` 名称，主线选择 `qcom,wcn7850-bt`。原厂备份同时包含 Hamilton 的 `hmtbtfw10/20.tlv`、多种 `hmtnv` 和 `uke-bt` 所需的 `msbtfw12`、`msnv12`。仅凭固件存在无法判定实际芯片。Surface 蓝牙包限制为 8280 子系统。这两个驱动都未打包。需先完成共享供电、BT_EN 156、四线复用和 UART10 实测，再通过 HCI 读取芯片、ROM 与板号，匹配固件和 NVM，接入 Windows 蓝牙传输栈。
- `bluetooth_a.img` 与 `bluetooth_b.img` 逐字节相同。FAT16 头声明 64 MiB，实际备份各 4 MiB，7-Zip 报卷尾提前结束。`pe-work/radio/firmware.py` 以只读方式核实两份 FAT 表相同、69 个文件的簇链均位于备份范围内，并检查了两版 Hamilton TLV 长度。`pe-work/radio/firmware.json` 仅存储文件名、长度、摘要和版本信息，记录的 TLV 字段来自候选固件，不代表实机 HCI 返回值。
- 已核对的微软 ADK PE 离线 SYSTEM 缺少 `BTHPORT`、`WlanSvc`、`nwifi`、`WdiWiFi` 和 `WiFiCx` 服务。可在此镜像验证串口和枚举。蓝牙配对、Wi-Fi 扫描与联网还需要包含对应协议栈的 Windows ARM64 环境。
