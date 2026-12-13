# muyu PCIe0 与 WCN7850 离线适配

## 结论

同批次备份确定了 AP 稳压器和 WLAN PDC 两组电压的不同用途。`cnss2.ko` 的 OF 表、PCI 表和主线设备树支持预期 ID `17CB:1107`。原厂 Android 留下了五次 RC0 建链和加载板文件的记录。微软更新目录中的 Qualcomm `1.0.4392.1500` 有原生 Windows ARM64 `PCI\VEN_17CB&DEV_1107` 通用项。THP18 的 Windows 日志中仍无 PCI 实例，未取得实际 REV、SUBSYS 或无线收发结果。

## THP19 启动检查

`ReadyToBoot` 调用 `MuyuPdcInspect()` 和 `MuyuLinkInspect()`。在 `muyu-boot.log` 中按以下顺序查看同一次启动的记录。

1. 受保护的 PDC 读取仅在诊断盘根目录存在 `muyu-pdc.once` 且内容为单个 ASCII 字符 `1` 时尝试。固件先改写为 `0`、刷新并回读，再记录 `WLAN PDC single attempt`。任一步失败都会跳过 SCM。原厂协议的单次调用可能阻塞，重启后不会自动重复。`WLAN PDC SCM` 中 `Available=1` 后只通过原厂服务读取白名单内的地址。两轮完整采样共 226 次。首个读错误会停止检查，不改用直接 MMIO。`Read` 单独记录读取状态，`Power` 记录供电预检结果。`Power PDC` 记录失败位置，`Power SDAM` 和 `Radio Ready PMIC` 提供板级配置和稳压器状态。
2. `RC0 Inspect` 与 `RC0 CESTA` 记录窗口、占用状态、互连、时钟表和资源查询结果。`WCN7850 THP19` 汇总供电与 RC0 预检状态。固件保留 `LinkTraining=Off`，不会申请电源、切换引脚或启动链路。仍需解决共享时钟仲裁、CESTA 释放和电源域超时。
3. `muyu-pe.log` 记录 PCI 根桥和 `WLAN_ID`。`bridge/` 仅提供受限配置读取逻辑和离线测试。Windows 还需要可处理失链的配置访问后端、DMA 映射和中断路由。不能用 `0x60000000` 直接发布线性 MCFG。
4. 含 `X:\Muyu\Wlan` 的诊断 PE 会在 `wpeinit` 后启动微软无线组件的内存测试，记录 `muyu-wlan.log`。`muyu-pe-init wifi` 可复查服务状态。该路径不会安装高通无线网卡包。组件启动成功、PCI 设备出现、网卡驱动绑定和实际联网须分别确认。

## 实机检查顺序

muyu 的 `PcdLogPciDiagnostics` 随 `PcdLogUsbDevices` 启用。EFI 在 BootMenu 和 ReadyToBoot 两次记录已安装的协议、ACPI 表长度和 GCD 描述符。THP15.1 实机两次都得到 `Root=0 Host=0 Enum=0 MCFG=0 IORT=0`。Ready 时唯一的 `PciIo` 句柄同时提供 USB 主控协议，PE 中 `PCI roots=0/0`，尚未发现 WLAN。`USB THP13` 标记沿用原有 USB 逻辑。

THP16 在 muyu 启用 `PcdMuyuRadioDiagnostics`。仅在 GCD 确认 MMIO 覆盖、支持且启用 UC、可读、无已登记所有者时读取四个 GCC 投票字及 11 个 TLMM 引脚。`Radio Menu` 和 `Radio Ready` 中的 `FFFFFFFF` 表示无法确认。此路径不访问 PCI 配置空间、控制器或电源时序寄存器。它没有开启时钟、初始化 PHY、建立链路或安装 PCI 根桥。

THP16.1 修复了早于 BootMenu 的 `Clock_InitBases failed`。`ClockDxe` 请求 `0x00100000` 起的 2 MiB GCC 窗口。原先单独声明的 `0x00152000` 页将其切开，导致整段 `SetMemorySpaceAttributes` 失败。现在由原厂驱动建立映射，诊断只查询已有描述符。构建前会检查 GCC、PCIe AHB、RSCC 和 AXI 窗口是否被静态描述符切开。

THP16.1 两次启动的 Menu 和 Ready 均未发现 PCI 根桥。GPIO 33 和 35 均为输入低，GPIO 118 为普通输出高，尚未切换为 `pcie0_clk_req_n`。13 项已核对的 GCC 分支投票中仅看到 `gcc_pcie_0_phy_rchng_clk` 置位。分支投票不能证明时钟实际运行。两次启动的 12 次 PE 采样、3 份 PnP 清单均无 `PCI\` 实例。

THP17 记录 `CmdDb`、`Rpmh`、`Npa`、`Icb`、`Hwio`、`Rsc` 协议句柄数。`PCI RC0 GCD` 的位 0 至 7 依次对应 PARF、PHY、DBI/ELBI、iATU、CFG、SM、CRM、RSCC。`MMIO` 和 `UC` 要求完整覆盖，`Owned` 表示某段有所有者，`Unknown` 表示描述符不完整或查询失败。代码只检查现有映射和协议，未申请供电、配置引脚、训练链路或发布根桥。`muyu-inventory.log` 另存 ACPI 和 PCI 总线设备 ID，便于区分根桥缺失、根桥未启动、下游无端点和驱动未绑定。

THP17 实机两阶段均为 `MMIO=E0 UC=E0 Owned=0 Unknown=0`，仅 SM、CRM、RSCC 已映射。THP18 按原厂 DAL 的完整范围声明 AHB 和 AXI，不拆分 GCC 或 RSCC。`PCI RC0 AHB` 和 `PCI RC0 AXI` 逐段核对属性和所有者。`Valid=1` 仅表示整段为可读、无登记所有者的 UC MMIO。`FirstIssue` 是首个异常地址。AXI 映射止于 `0x61FFFFFF`，未覆盖 DTS 中下游 BAR 窗口的最后 32 MiB。

Menu 阶段无根桥且只有一个 CmdDb 提供者时，先核对原厂协议版本、入口、代码 CRC 和表地址，再查询 `SN4 SH1 SH0 MC0 ACV`。`BCM=1F` 表示五项均可解析。没有提交互连或电源投票。`Radio Menu PMIC` 和 `Radio Ready PMIC` 记录九路供电的 `PPID=APID/身份/状态/运行设定码`，均为十六进制。未就绪记为 `0`，复读变化为 `FFFFFFFE`，其他未确认情况为 `FFFFFFFF`。设定码不能直接当作实际电压。使用 `python tools/check_muyu_radio.py --zig <zig.exe>` 可检查两个原厂窗口、寄存器表和模拟读错误。

原厂 AOP 的 S3E 静态范围为 1600–2400 mV。在本机备份的离线指令回放中，SID 0 的 `0x70AC=1` 会将其改为 806–1003 mV，`0x70AE` 非零则将 S1B 下限提高至 1880 mV。历史 XBL 日志显示选择了 HMT，当前选择值和实际稳压状态仍待确认。THP18 未修改这些字段，未训练 PCIe 链路，也未安装根桥、MCFG 或 IORT。

`Radio Ready GCD` 按页记录三个十六进制掩码。`MMIO` 表示完整覆盖，`UC` 表示满足上述缓存和读权限条件，`Owned` 表示有镜像或设备句柄。低六位依次对应 `0x01D01000` 起的六页 CRM，位 6–9 对应 `0x01D07000` 起的四页 SM。位 10 为 GCC `0x00152000`，位 11 为 GPIO 33 `0x0F121000`。掩码仅描述映射，不能证明供电、访问许可或所有权已转交。

1. 在同一次启动的 `muyu-boot.log` 中比较 `Root`、`Host`、`Enum`、`Io`、`Clock`。它们分别统计 RootBridgeIo、HostBridgeResourceAllocation、PciEnumerationComplete、PciIo 和 Qualcomm Clock 协议句柄。`0` 表示未找到，`-1` 表示查询失败。`Root` 与 `Io` 各记录前四条路径。`UsbHc=Success` 表示同一句柄提供 USB 主控协议，可能来自 xHCI 仿真。仅凭 `Io` 非零无法判断 PCIe 已建链。
2. `ACPI=Success` 表示已完成表头遍历。此时 `MCFG` 和 `IORT` 是表头声明的字节数，`0` 表示未找到。`PCI GCD Type/Owned` 按十六进制地址列出 PARF、PHY、DBI/ELBI、iATU、配置窗口和控制器状态区首地址的 GCD 类型及是否有分配者。`0` 为不存在，`3` 为 MMIO，`-1/-1` 为查询失败。首地址的描述符无法证明整个范围可访问或已供电。
3. 在 `muyu-pe.log` 中比对 `PCI roots`、`MCFGBytes`、`IORTBytes`、`WLAN_ID`。根桥计数为已启动数和存在数。确认实际端点、板级 ID 和中断及 DMA 路由后再验证驱动绑定。`Configured services` 只检查注册表启动配置。早期基础 PE 缺少 WiFiCx、NativeWifiP 和 WlanSvc。

## 独立验证

`uefi/` 内的只读配置库复用既有地址规划与端点检查逻辑。运行 `python -B Resources/Drivers/muyu-radio/uefi/verify.py --emulate-arm64` 可对合成根桥和端点进行验证。实机尚无可处理失链或总线异常的配置访问后端，THP16 未接入该库。详见 `uefi/README.md`。

在仓库根目录运行 `.\pe-work\radio\verify_pcie.ps1 -StockOnly`。此模式使用本地 LLVM、WDK、libfdt、iASL、`.venv`、原厂备份和参考资料，不访问 WIM、不下载驱动。省略此开关会走独立的历史候选包和 PE 依赖检查流程。两种模式均不构建 UART。

| 文件 | 用途 |
| --- | --- |
| `pe-work/radio/muyu_pcie_arm64.lib` | 原生 ARM64 静态库。保留栈保护，交给 WDK 内核调用者链接。没有 INF、DriverEntry 或安装动作 |
| `pe-work/radio/pcie.asl` | `\_SB` 中未绑定的控制器资源模板、非预取 MMIO 窗口和 INTx 路由候选。无 Device、HID、CID、方法或操作区域 |
| `pe-work/radio/rc0_report.json` | 同批次镜像、覆盖层、电源路径、Android 时序、配置访问、SID、CESTA 和时钟证据 |
| `pe-work/radio/verify_rc0.log` | 本轮独立验证。`BLOCK` 标记实机集成条件不足，`PASS` 只覆盖所列离线检查 |
| `pe-work/radio/pcie_report.json`、`verify_pcie.log` | 早期驱动候选与 PE 检查记录。电压和启动条件以同批次 RC0 报告为准 |
| `pe-work/radio/catalog/qcwlanhmt8380/` | 原始候选包，单独存放，未进入自动加载目录 |

对未来已经采集到的文件，可从仓库根目录执行以下只读检查。示例中的三个输入文件当前尚未采集。配置文件从偏移 0 开始，至少 256 字节，小端。配置检查仅支持单个直连端点，要求桥主总线为 0、次总线为 1、两端报告相同的非训练中 Gen1 至 Gen3、x1 或 x2 链路、网络类别 `0280` 和常规 MSI 能力。结果报告 SUBSYS、REV 和 MSI 容量，无法证明实际中断已投递。

```powershell
.\pe-work\radio\check_pcie.exe .\pe-work\radio\00-00-0.bin .\pe-work\radio\01-00-0.bin
.\.venv\Scripts\python.exe -B .\pe-work\radio\inspect_iort.py .\pe-work\radio\muyu-iort.bin
```

IORT 检查针对本板预期的单段、APPS SMMUv2、单 ITS 拓扑。依据 `Mu_Basecore/MdePkg/Include/IndustryStandard/IoRemappingTable.h`，检查校验和、边界、节点类型和两条 ID 路由。未覆盖所有合法 ACPI 拓扑。测试使用内存构造的数据，未输出或安装 IORT。`pcie_merged.aml` 仅用于在 DSDT 副本中验证符号与固定资源，不可直接用于固件。

## Windows 包

`wlan/` 提供独立的 ARM64 WinPE 测试程序和构建脚本。它从本地 Windows 镜像的恢复环境组件库提取对应 26100.1 的微软文件，复核签名、驱动依赖和目标 PE 导入。以下手动流程供没有集成 `X:\Muyu\Wlan` 的 PE 使用。仓库不含这些微软文件、高通无线固件、驱动包或板级数据。

从仓库根目录构建，准备 `packages/install.wim` 索引 3、`pe-work/radio/catalog/d8265830-14dc-43bb-9a44-33e654974577.cab`、wimlib、7-Zip、Windows SDK 26100、LLVM 和安装了 `pefile`、`python-registry` 的 Python。构建脚本固定核对本轮安装镜像、WinRE 及 CAB 的摘要。`MUYU_PE_WIM` 指向要验证的实际 PE，`MUYU_WLAN_DIR` 为新的输出目录。

```powershell
$env:MUYU_PE_WIM = "$PWD\pe-work\adk-test\boot.wim"
$env:MUYU_WLAN_DIR = "$PWD\pe-work\wlan-test"
python -B Resources/Drivers/muyu-radio/wlan/build.py
python -B Resources/Drivers/muyu-radio/wlan/verify.py
```

将验证过的 `manual` 目录单独放在诊断盘上，例如 `muyu-wlan`。在全新启动的 ARM64 RAM PE 中进入该目录，依次运行 `check.cmd`、`stack.cmd RAM-ONLY`、`status.cmd`。仅在前一步成功时继续。第二步在内存系统中登记组件和网络过滤器，失败后重启 PE 即可丢弃本次修改。`WLAN API OK, interface count=0` 仅说明 API 可用。原始恢复环境与本版都有七项 WlanSvc 延迟导入尚待运行时核对。未在实机验证服务启动。

`radio.cmd` 是独立的原厂驱动绑定实验。当前缺少真实 PCI 端点和板级数据验证，不运行该项。加载不匹配的板文件可能导致系统挂起或蓝屏。此工具不会主动扫描、联网或收集凭据。

Microsoft Update Catalog ID 为 `d8265830-14dc-43bb-9a44-33e654974577`。CAB SHA256 为 `5B2933F8C066C392CC70A30CF65E96207D4E5CDC6D0E20FB2BBE998234494A41`。目录下载链接固定在 `verify_pcie.ps1`。CAB 与解包目录逐字节核对，CAT 由 Microsoft Windows Hardware Compatibility Publisher 签名，SYS 由 QUALCOMM Inc. 签名。SignTool `/kp /c` 验证 33 个成员，包括 INF、SYS 和固件。

- `qcwlanhmt8380.inf` 第 29、33 行的 `NTARM64.10.0...22000` 通用匹配使用 `QcWlan_BERYLLIUM.ndi`，无 SUBSYS 要求。第 39 至 49 行的 11 个 NCM865A 项均限定 SUBSYS。只有真实枚举的完整 ID 才能决定更精确的匹配。禁止将通用项改指向专用节。微软目录将这个发行包列为 Windows 11 24H2 及后续版本，INF 下限不保证早期版本所有框架可用。
- 原生机器码 `0xAA64`。服务 `qcwlan`，按需启动，KMDF 1.33、NetAdapterCx 2.2、WifiCx 1.2。离线 ADK PE 能解析 5 个模块的 139 个静态导入。`WifiCx` 属于动态绑定，PE 缺失 `wificx.sys` 和相应服务，同时缺失 `WlanSvc`。单独加入此驱动无法提供完整 WLAN 功能。后续联调需要有对应组件的 ARM64 Windows 环境。
- INF 使用 `MSISupported=1`、`MessageNumberLimit=16`，启用 DMA remapping 兼容声明并引用 `PciASPMOptIn.HW` 和 `PciD3ColdSupported.HW`。16 是上限，实际分配和恢复能力尚未验证。
- 通用节使用 `bdwlan.elf` 和附加板文件。包内 `wlanfw20.mbn` 带 `WLAN.HMT.1.1.c5-00310` 标识。与备份 `modem_a.img` 的 `image/kiwi` 内 O81、O81GL、两版 AMSS 和 PHY 文件均无整文件哈希匹配。哈希差异本身不能判定射频兼容性。未选择地区、替换校准、改动固件、INF 或签名。

## 电源接口

同批次 `../muyu-backup/raw-v2` 对应 `muyu MP CN 10.9.0`、`HwId=0x90000`、芯片 642、槽 A 和 `OS3.0.307.0.WOYCNXM`。核对了 19 份分区摘要、`boot`、`vendor_boot`、`dtbo` 的 AVB 描述和 `vendor_dlkm` 的 verity 树。AVB 使用备份内嵌公钥验证，未建立独立的外部信任根。内核为 `6.1.138-android14-11-g7b9e94e37cfa-mi`，同批次模块 vermagic 为 `6.1.68`。

四份原厂基树合并同批次覆盖层后，S1B、S2B 的 min/max/init 均一致。`__fixups__` 分别指向 `fragment@112`、`fragment@111`。`cnss2.ko` 从 `qcom,%s-config` 读取范围，经 `regulator_set_voltage()` 提交 AP 请求。`qcom,pdc_init_table` 的 11 条命令经 `qmp_send` 发给 AOP `wlan_pdc`，另有固件 CPR 更新路径。两组数值的用途已经区分，实际输出电压和共享投票仲裁仍需回读。

| 资源 | 原厂 VRM | 主线或 PDC | 处理 |
| --- | --- | --- | --- |
| S1B `smpb1` | 1856 mV | PDC upval 1864 mV | CNSS 1856–2040 mV 与 AP 约束交集为 1856 mV |
| S2B `smpb2` | 1256 mV | PDC upval 1316 mV | CNSS 1256–1408 mV 与 AP 约束交集为 1256 mV，与 UFS VCCQ 父电源共用 `0x347` |
| S3E `smpe3` | 300–1004 mV，CNSS 限制 940–1003 | 940–1004 mV | WLAN 交集 940–1003 mV。原厂旧 BT 节点有冲突的 IPA 描述，需要独立核实 |
| S3B `smpb3` | 968–1040 mV，初始 984 | PDC upval 976 mV | 保留区间，不把 upval 当成 AP 固定投票 |
| L7B、L5B | 1800、1200 mV | 相同 | L5B 与 UFS 参考时钟共用 `0x34A` |
| L4E `ldoe4` | 1620–2000 mV，ANT_SHARE 限制 1800–2000 | 1800–2000 mV | 单列 WLAN 依赖，保留主线 always-on |
| L3B、L4B | 880–920、1200 mV | 相同 | 原厂 RC 缺少直接供电声明，二者均与 USB PHY 共享，L4B 也与 UFS PLL 共享。只检查状态 |

`MUYU_UNVERIFIED` 默认拒绝所有申请。仅保留 `MUYU_STOCK_VRM` 配置，必须确认共享投票、WLAN PDC、PHY 电源和 CESTA 所有权才能进入 WLAN 流程。旧 BT 节点的 IPA 要求 1600–2400 mV，超过 S3E 上限 1004 mV，`VerifiedBtSupplyMap` 默认关闭。`hwid.ko` 和 `cnss_get_clk` 分支表明本机跳过默认 `rf_clk` 投票，无法推断参考时钟实际状态。GPIO135 是小米 SAR 输入。RF 参考、L3B 和 L4B 仅交给 `Observe`，申请及释放均不调用 `Change`。

调用方提供清零后的 `MUYU_POWER`，持有同一外部锁并串行使用同一后端。`Busy` 只防重入。共享电源由首个使用者申请，最后一个使用者释放，只可撤销自己的票。`Preflight` 需检查资源所有权、命令数据库、AOP/QMP、限时回滚和 DMA 隔离，释放前确认已停止 DMA 和中断。回调目前仅在主机模拟中使用。

原厂 `qcom,boot-option=1` 由客户端请求枚举。先满足 CNSS 电源及 `WLAN_EN`，再进入保持 PERST、检查 PHY 电源、准备互连和时钟、等待 PHY、配置 RC、释放 PERST 和建链的流程。`WLAN_READY` 的 100 ms 来自主线 WCN7850 配置，GPIO 34/80 握手还需验证。原厂 PERST 断言和释放后的默认等待各为 1000–1005 µs，PHY 就绪后有 10 ms `ep-latency`。`oops.img` 五次重新使能记录中，PHY 就绪到释放 PERST 为 10.175–20.060 ms，释放到建链为 16.024–35.406 ms。随后 `cnss_pci 0000:01:00.0` 请求 `amss20.bin`，五次均下载 `kiwi/bd_o81.elf`，长度 88800 字节。这些记录不代表冷启动的保证时限。

`MUYU_OK` 表示当前步骤已完成，`MUYU_RETRY` 保证当前步骤未改变状态。申请失败时逆序回滚本次新增依赖，释放失败保留 `Pending`，只允许同一使用者重试释放。状态不明确时必须返回 `MUYU_UNKNOWN`，停止后续动作并由外部所有者重新核对现场。不得通过清零结构来绕过不确定状态。

## PCIe0 实机依赖

1. 原厂 `Resources/DTBs/muyu.dts` 第 17075 行为 RC0，第 28617 行为 `cnss-kiwi`。主线 `sm8635-xiaomi-muyu.dts` 第 427、1320、1332、1347 行给出 PMU、根端口、端点与 PHY。`pe-work/uke-efi/Platforms/Xiaomi/ukePkg/Acpi/UkePeripherals.asl` 及 `pe-work/uke-latest/drivers/uke-wpss` 描述 WPSS/QCA6750。禁止使用其 HID、CE 中断和固件。`uke_rpmh_agg.c` 的 S3E 1900–2350 mV 超出本板范围。只参考多使用者投票及回滚设计。
2. 原厂备份 `gcc-cliffs.ko` 和 `pinctrl-cliffs.ko` 复核 13 个相关分支、2 个复位和 7 个 GPIO 地址。复位偏移 `0x6B000`、`0x6C01C` 相对 GCC `0x00100000`。GDSC `0x16B004`、`0x16C000` 由 `0x15214C` 位 0、1 协调。PCIe 与 UART5 共用 GCC 投票字 `0x52008`，需要跨驱动仲裁。115 条 PHY 序列已离线检查范围和哈希，未执行。
3. THP16.1 撤销了 PARF、PHY、DBI/ELBI、iATU 和 CFG 的早期局部映射。原厂 DAL 将 PCIe AHB 和 AXI 描述成 `0x01C00000+0x8000` 和 `0x60000000+0x2000000` 两个完整窗口。SM 和 CRM 落在 `ClockDxe` 请求的 `0x01D00000+0x15000` 内，仍需验证所有权。DBI `0x60000000` 长 `0xF1D`，与 ELBI `0x60000F20` 共页。直接发布以 `0x60000000` 为基址的线性 MCFG 会让 `00:00.1` 指向 `0x60001000` 的 iATU。`MuyuPlanConfigRead` 只规划段 0、总线 0/1、devfn 0 的对齐访问，要求权限、资源和配置锁，端点额外检查链路、总线号及 iATU 快照。`0x60100000` 的 1 MiB 窗口只用 4 KiB CFG0，目标 `0x01000000`。非预取 MMIO 限定 `0x60300000–0x63FFFFFF`，未暴露 I/O 窗口。仍缺 Windows 配置访问后端。
4. MADT 有 ITS 0 `0x17140000`。两份原厂 XBL 配置的 `NAMEDNODE_PCIE0` 均为类型 1，6 条厂商映射，未见类型 2 根桥和类型 0 ITS 组。`IortDtDxe` 只修改 UFS 属性。USB 日志 `pe-work/thp12/usb-135752` 有 5 次 EFI IORT Not Found 和 10 次 PE 状态 1168，PCI 实例数为 0。实际系统需证明 RID `0x0000/0x0100` 分别映射到 APPS SMMU `0x15000000` 的 `0x1400/0x1401` 以及对应 ITS DeviceID。DTS 的 IOVA 池、IPA 地址均不可当成物理 MMIO 或新增 RAM 保留区。
5. `MuyuPlanRoute` 按 CRC8 多项式 `0x07` 计算槽 `0x00/0x15`，端点 PARF `+0x2054` 预期 `0x01000100`。XBL 的厂商编码 `0x11400` 等仍需确认归属。IORT 和 ITS 路由只生成内存测试模板。`cnss_wlan_region` 为 4 MiB 对齐的 32 MiB 可复用池，固定 `wlan_msa_region` 已禁用，未增加内存保留。
6. CESTA 相关的 `pcie_crm` 范围 `0x01D01000–0x01D06FFF`，GSI 280，涉及客户端 0/5、13 个状态机字、7 个分支和 PARF `+0x2C48` 的 CLKREQ。Windows 端还需确认控制权、供电回读、配置访问、DMA 和 MSI 路由，然后读取真实 VID/DID、REV、SUBSYS、链路与板级数据，评估原包的绑定和 D0、D3 恢复。当前离线结果不能作为上电或装载网卡的依据。
