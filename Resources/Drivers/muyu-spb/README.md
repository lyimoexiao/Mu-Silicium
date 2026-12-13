# muyu 四路 I²C 控制器

`muyuspb` 是 Windows ARM64、KMDF 1.33、SpbCx 1.1 的按需启动控制器。一个包匹配四个独立设备实例，每个实例按顺序处理自己的请求。只支持下表中的寄存器选择和重复起始读取。加载、启动和打开连接均不会发起 I²C 传输。

| ACPI 名称与 ID | GENI 基址 / GSI | SDA / SCL | 速率 | 接受的 7 位地址及操作 |
| --- | --- | --- | --- | --- |
| `I2C0` / `MYUI0000` | `0x00A80000` / `0x181` | 52 / 53 | 400 kHz | KTZ8866 `0x11`，选择 `04`、`05` 或 `08`，读 1 字节 |
| `IC12` / `MYUI000C` | `0x00890000` / `0x26A` | 176 / 177 | 400 kHz | KTZ8866 `0x11`，同上 |
| `IC11` / `MYUI000B` | `0x0088C000` / `0x269` | 44 / 45 | 400 kHz | 四颗 AW88261 `0x34` 至 `0x37`，选择 `00`，读 2 字节 ID |
| `I2C8` / `MYUI0008` | `0x00880000` / `0x195` | 0 / 1 | 1 MHz | OV32D40 `0x10`，选择 `30 0A`，读 2 字节 ID |

`I2C0` 的 WCD939x `0x0E`、`IC12` 的 FM19511 `0x57`、`I2C8` 的 EEPROM `0x51` 只列入板级资源核对，拒绝打开和传输。原厂相机节点的 `reg = <0x20>` 对应主线和媒体资源中的 7 位 `0x10`，不对 `0x20` 发命令。没有地址扫描、通用写入、亮度调整、功放配置、摄像头上电或 USB 切换功能。

## 构建与核验

在仓库根目录使用本机 LLVM、MSVC 链接器及 WDK/SDK `10.0.26100.0` 执行以下命令。

```powershell
.\tools\build_muyu_spb.ps1 -OutDir .\pe-work\thp13\spb-guard
.\.venv\Scripts\python.exe -B .\pe-work\spb-next\verify.py --build .\pe-work\thp13\spb-guard
```

构建默认生成未签名文件，传入 `-SignThumbprint` 后分别签署驱动及目录文件。包在输出目录 `manual/muyuspb/`。编译时核对 `pe-work/uke-latest/SOURCE-SNAPSHOT.json` 的 SHA-256、`uke_qup_i2c_hw.c`、头文件和 MIT 许可，包内附 `uke-LICENSE.txt`。只链接硬件辅助函数。未引入 uke 的板级控制器入口、时钟投票、引脚设置、音频所有权或设备 ID。构建不依赖 I²C3 驱动、背光驱动或媒体库。

离线验证需要 `pe-work/i2c/stock/super/lib/modules/i2c-msm-geni.ko`、`pe-work/uke-efi`、`pe-work/media-next/media.asl` 和 `pe-work/adk-diag/verified`。`verify.py` 在输出目录编译 DSDT 与媒体模板副本，核对 MMIO、GSI、AML 校验和、连接描述符、INF、SYS/CAT 摘要、框架版本和 WinPE 导出。`evidence.json` 保存本地输入哈希和板级参数。x64 测试使用模拟 ACPI、模拟 GENI、实际 AML 连接描述符、`muyu-power/backlight.c` 和 `muyu-media/identity.c`，不加载内核驱动。测试中的读数与芯片 ID 均为模拟值。

## 硬件依据

- `Resources/DTBs/muyu.dts` 中的 `i2c@a80000`、`i2c@890000`、`i2c@88c000`、`i2c@880000` 给出控制器、SPI 中断号、引脚及外设。ACPI GSI 为 SPI 号加 32。以 `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` 和 `sm8650.dtsi` 复核。`UkePeripherals.asl` 的 `I2CA`、`I2C9` 分别对应这里的 `IC12`、`IC11`。muyu 使用 Awinic 功放，前摄还需独立的复位、MCLK 和供电。
- 原厂 `i2c-msm-geni.ko` 对应 19.2 MHz XO 的分频、高、低、周期为 400 kHz 下的 `2/7/10/24` 和 1 MHz 下的 `1/3/9/18`。后者覆盖 uke 的 `1/2/8/18`。主线补丁 `0008-media-i2c-*` 及媒体客户端给出 OV32D40 `0x300A` 的识别值 `0x5632`。功放由媒体客户端检查 `0x2113`。
- `Binaries/muyu/QcomPkg/Drivers/ClockDxe/ClockDxe.efi` 的分支表、时钟域和投票位与下表逐项比对。每个实例只申请本地 GENI `0x4000` 和只读 GCC 分支 `0x48` 字节，再核对原始中断号。轮询传输不注册 ISR。

| 总线 | 分支 / RCG | 共享时钟 / 投票寄存器 | 所需掩码 |
| --- | --- | --- | --- |
| 0 | `0x118004` / `0x118010` | `0x123000` / `0x152008` | `0x007C0000` |
| 12 | `0x11E4E4` / `0x11E4F0` | `0x123150` / `0x152010` | `0x0000010F` |
| 11 | `0x11E3AC` / `0x11E3B8` | `0x123150` / `0x152010` | `0x0000008F` |
| 8 | `0x11E004` / `0x11E010` | `0x123150` / `0x152010` | `0x0000001F` |

1.0.0.3 与 I²C3 共用 `gclk.h`。THP19 同时打包两个控制器时，RAM PE 在 `wpeinit` 后对缺少驱动的实例执行 `drvload`，遇到冲突驱动或异常实例会跳过对应包。`muyu-pe-init i2c` 可重复核对。`muyu-i2c.log` 中的 PnP 结果表示服务绑定和启动情况。进入 D0 后只采样两次共享时钟与本地分支，不映射 GENI。寄存器高四位仅接受原厂 ClockDxe 所用的 0 和 2。`ClockVotes`、`SeBranch`、`XoMask`、`ClockResult`、`ClockStatus` 后缀为十六进制总线号。结果码 0 至 5 分别为时钟检查通过、缺票、分支关闭、无共同 XO 槽位、查询失败和映射失败。缺失字段不能当成零。即使全部通过，也须另行验证设备应答和所有权。

仅在明确授权的外设读取时映射引擎，前后各调用一次无参数 `GCLK`，每次设置 25 ms 超时并严格检查返回的单个 ULONG、所需投票、本地分支与 XO 配置。两次采样都必须确认引擎当前选择的 XO 槽位。固件必须已设置对应分频与 SCL 时序，驱动不会写入 GCC、GENI 时钟选择、分频和 SCL 计数寄存器。静态校验无法证明操作期间固件持续保持投票。

## 手动测试边界

未签名包不能直接用于要求签名的系统。仅在已具备对应 ACPI 和驱动加载条件的目标测试环境中使用。先检查控制器均匹配专用 ID，保留 I²C3 键盘原驱动。控制器不匹配通用 `QCOM0511`。`MBLT` 保持原有的两条独占连接。媒体模板只提供连接格式，仍需实际的媒体客户端和授权的电源管理。

`HKLM\SYSTEM\CurrentControlSet\Services\muyuspb\Parameters` 中的 DWORD `EnabledBuses` 默认 `0`，每次读取前检查。位号为十进制总线号，只认 `0`、`8`、`11`、`12` 四位。其他位一旦置位，全部拒绝。只有确认固件已交接、引脚和供电正确、时钟持续有效且没有其他主控访问时才允许相应位。原厂 I²C0 标记为 `qcom,shared`，空闲电平不能证明所有权。没有以上证据时保持关闭。

双背光掩码为 `0x1001`。确认两路均可独占后，现有 `muyulight` 可通过 `muyu-power.exe` 按需查询。每路连续读取两轮 `04/05/08`，一共 12 个 `IOCTL_SPB_EXECUTE_SEQUENCE`。控制器仅接收来自内核的两个零延时传输，成功上报选择字节与读出字节之和，背光为 2、功放为 3、前摄为 4。失败上报 0。测试完毕将掩码归零。

`Result0`、`ResultC`、`ResultB`、`Result8` 记录各总线最近一次通过请求格式检查后的结果，`Status0`、`StatusC`、`StatusB`、`Status8` 记录对应 NTSTATUS。缺失值不能视为成功。

| 十进制结果 | 含义 |
| --- | --- |
| 0、1 | 完成、未授权 |
| 2、3 | 共享或本地分支异常或投票不足、XO 或现有时序不符 |
| 4、5、6 | GENI 协议错误、非 FIFO 模式、控制器忙或存在未处理状态 |
| 7、8 | FIFO 异常、线路或输出状态异常 |
| 9、10、11、12、13 | NACK、传输或回读错误、超时、短读、无法安全停止或恢复 |
| 14、15 | ACPI 时钟查询失败、MMIO 映射失败 |

驱动临时配置 GENI 本地寄存器，选择寄存器后以重复起始读数据。不会修改 GCC、TLMM、PMIC、DMA 或 GSI 配置。遇到超时只尝试有限次数的取消与中止。超时、长度回读失败、残留 FIFO 或无法安全恢复会停止该实例的后续请求。总线仍忙或 FIFO 不干净时保持中断屏蔽，停止测试并冷启动。尚未验证真机 PnP、ACPI 方法返回、供电、时序和总线应答。
