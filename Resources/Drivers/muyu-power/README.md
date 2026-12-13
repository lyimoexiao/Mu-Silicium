# muyu 电源和背光只读诊断

适用于 Xiaomi Pad 7 Pro（SM8635）的 Windows ARM64 诊断包。两个驱动均为 KMDF 1.33、按需启动。构建只生成未签名包，尚未在平板上验证。未注册 Windows 电池类、AC 适配器、亮度调节或充电策略接口。

## 构建和输出

从仓库根目录运行。使用本机 LLVM、MSVC 链接器及 WDK/SDK 10.0.26100.0。

```powershell
.\tools\build_muyu_power.ps1 -CheckHost
.\tools\build_muyu_power.ps1 -WithKeys -CheckHost
```

独立包位于 `pe-work/power-next/build`。含按键的包位于 `pe-work/power-next/build-keys`。两者是同一设备的可选版本，只选其中一套。各目录包含 `drivers/muyupower`、`drivers/muyulight`、`muyu-power.exe`、`muyu-telemetry.lib` 和链接映射。Inf2Cat 只生成目录文件。实际加载还需要适用于目标系统的签名。

`-WithKeys` 编译 `../muyu-keys/keys.c` 并链接 ARM64 `vhfkm.lib` 及 `libcntpr.lib`，只在输出的 `muyupower.inf` 中加入 `vhf` 下层筛选器。需要目标系统已具备 VHF。独立构建不依赖按键源码或 VHF。两个版本使用相同的硬件 ID 和服务名。按键版每约 20 ms 调用一次 `MuyuKeysPoll`，按键模块负责去抖、报告、RTC 采样和驱动参数中的状态值。`KeysVhfStatus` 需要独立检查，启动电源驱动并不能证明 VHF 创建成功。退出 D0 时同步停止定时器，再释放按键模块，最后在释放硬件时解除映射。

## 资源和读数

`pe-work/power-next/power.asl` 为 `\_SB` 下的两个独立设备片段。已有相同节点时无需再次添加。不要让第二个驱动映射 SPMI 资源。

| 设备 | 依赖 | 提供的数据 |
| --- | --- | --- |
| `ACPI\MYUP0001`，`MPWR` | SPMI v7 只读 core `0x0C400000 + 0x3000`、EE0 observer `0x0C440000 + 0x8000` | BCL v5 电压和电流估算、原始 ADC、Type-C 连接和 VBUS 状态 |
| `ACPI\MYUL0001`，`MBLT` | `I2C0` 和 `IC12` 的 SpbCx 控制器，均为 7 位地址 `0x11`、400 kHz | 两颗 KTZ8866 的 11 位 DAC 值和使能位 |

`muyupower.sys` 仅通过一个 PASSIVE_LEVEL 定时器访问 observer。每次进入 D0 校验仲裁器版本和 APID 数量，使用每个 PPID 的首个映射。每次读前复核映射，拒绝未知组合。只向 observer 命令槽提交 `EXT_READL`。未映射写通道、配置区或中断区，无对外原始寄存器接口。超时或错误会隔离该通道，直至下次进入 D0。允许的 13 种读取如下。

| PPID | 偏移和字节数 |
| --- | --- |
| `0x747` PM7550BA BCL | `01`、`03`、`0E` 各 1 字节，`76`、`86` 各 2 字节 |
| `0x72B` Type-C | `06`、`08`、`0B` 各 1 字节 |
| `0x013` PON、`0x18D` GPIO6 | 各自的 `10` 读 1 字节 |
| `0x061` RTC | `46` 读 1 字节，`48` 读 1 或 4 字节 |

`1.0.0.2` 另在每秒采样中读取 `0x19B` 和 `0x19E`，共用同一个 observer，要求每路有唯一映射。读取 `00`、`04`、`40` 各两字节和 `08`、`45`、`46` 各一字节，就绪时另读 `42` 两字节。新的 `IOCTL_MUYU_RAILS_QUERY` 只返回缓存，原有电源查询结构保持不变。`muyu-power.exe` 同时记录序号和结果码，仅当 `result=9` 时解读两次一致的设定值。`valid=1` 表示运行设定就绪且落在参考档位上。它无法测量实际模拟电压。

S1B 和 S2B 的 AP 初始请求分别为 1856、1256 mV，无线 PDC 上电请求为 1864、1316 mV。工具分别标记数值是否匹配，无法推断当前投票归属。S2B 同时关联 UFS。该驱动不修改电压或电源投票，诊断失败也不影响其他通道。

`muyu-power.exe` 查询内核缓存及按需读取背光。控制台返回值按位表示不可用的数据，`1` 为 BCL，`2` 为 Type-C，`4` 为背光。`blocked mask` 从低位到高位依次为 BCL、Type-C、PON、GPIO6、RTC。管理员或 SYSTEM 可读取。`muyu-power.exe` 不设置电源状态，也不把 VBUS、USB Host 供电或电流符号用作正在充电的证明。

背光驱动核对两路 Resource Hub 描述符后才打开连接。只有用户查询时才发出单字节寄存器选择加单字节读取，限 `04`、`05`、`08`，每路连续采样两次。短传输、单路失败或不稳定时整组读数无效。`muyu-i2c` 的键盘专用 I²C3 驱动不能提供这两条总线。I²C0 还连接 USB-C 复用器，I²C12 还连接 NFC。此驱动不扫描总线、不配置引脚、偏压、时钟或亮度。

## 硬件证据与边界

- 原厂 `Resources/DTBs/muyu.dts` 第 11757、11914、11988、12221、12708、12856、28556 行定义了仲裁器、PON、RTC、GPIO6 和 BCL。备份中 `spmi-pmic-arb.ko` 的 `pmic_arb_offset_v7` 和 `pmic_arb_apid_map_offset_v7` 确认 observer 步长 `0x20`、EE 步长 `0x8000`、映射表偏移 `0x2000`。EFI `BootManager.c` 的 `ReadSpmiByte`、`LogUsbPmic` 也使用该路径。`uke-spmi` 的 `UkeSpmiFindApid` 说明了同一 PPID 可能有后续影子映射。
- 原厂 `vendor_boot_a` 的 `bcl_pmic5.ko` 中 `bcl_probe`、`bcl_read_vbat_tz` 和 `bcl_read_ibat` 确认了寄存器及换算系数。电流采用 `uke-battery` 的有符号 64 位换算。原厂模块在 `0xed0` 使用无符号除法，零值也有缓存处理。此处保留原始码，方向及精度有待实测，不根据电压猜测电量。`rtc-pm8xxx.ko` 的 `pm8xxx_rtc_read_rtc_data` 复核了四字节读取和低字节回绕检查。
- 原厂 DT 第 16130、16968 行及 `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` 第 1055、1145 行确认双 KTZ8866。原厂 `msm_drm.ko` 的 `ktz_update_status` 在 `0x18f8b4` 至 `0x18f8d8` 将 11 位码拆为低 3 位和高 8 位，寄存器 `08` 的位 6 控制使能。`ktz8866_backlight_update_status` 对 12 位逻辑亮度先分段再查表。因此仅显示硬件码，不能直接换算为系统百分比。
- 原厂 DT 第 14077、15047 行将电池和 UCSI 接到 `PMIC_RTR_ADSP_APPS`，电池依赖 `msm/adsp/charger_pd`。`UsbAdsp.c` 和 `UsbUcsi.c` 只负责 EFI 阶段。`pe-work/thp11/usb-133931/muyu-boot.log` 显示 PIL 和 GLINK 成功后 PMIC 连接仍超时。`uke-adsp` 的通道 2 接收队列按通道出队，直接消费会抢走 UCSI 消息。检测到已核验的 `uke` 头文件时，查询工具仅使用 `IOCTL_UKE_ADSP_GET_STATUS`。
- `qti_battery_charger.ko` 的 `battery_psy_get_prop` 在 `0x5610` 至 `0x5634` 使用 owner `32778`、类型 `1`、长度 `24`。`power.c` 的八个属性限定在 `0x30` 和 `0x32` 的 GET 子集内，均避开主线补丁 `0015` 需要位移的电池字段。编码和解码函数保留在静态库内，当前驱动不收发 GLINK。实时电量与充电状态仍需经按 owner 分发且带超时和请求匹配的 Windows 传输层验证。没有发送 SET、通知订阅或快充协商命令。

`pe-work/power-next/verify.py` 依赖本地原厂模块、`.venv` 中的 `pefile`、离线 WinPE 及 `iasl`，核对两套导入表、VHF 链接、原厂模块指令和 ACPI 二进制描述符。所有 ACPI 编译都在工作目录副本内进行。验证日志和本地原厂模块留在 `pe-work/power-next`。
