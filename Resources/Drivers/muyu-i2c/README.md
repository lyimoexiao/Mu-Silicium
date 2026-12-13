# muyu I²C3 控制器与键盘诊断

这里有两个独立的 Windows ARM64 KMDF 1.33 包。`muyui2c` 提供受限的 SpbCx 1.1 控制器，`muyukbd` 是 Nanosic 803 的单帧诊断客户端。THP19 在 RAM PE 启动后为 `ACPI\MYUI0003\3` 加载专用控制器。键盘客户端仍须手动加载。两者均未在真机验证，不匹配 `QCOM0511`、`QCOM0610`、`PNP0C50`，也不提供 HID 输入、键盘认证、MCU 固件升级或电源控制。

`muyui2c` 1.0.0.3 和 `muyuspb` 共用 `../muyu-spb/gclk.h`。进入 D0 时仅核对时钟，不映射 GENI。每次 `GCLK` 限时 25 ms，检查 `0x023C0000` 所需位、只读 SE3 分支状态与两轮采样共有的 XO 槽位。获准的单帧读取会在映射引擎前后重新检查，且只接受固件已选好的 XO、400 kHz 分频和 SCL 计数。不会写入 GCC、GENI 时钟选择、分频或 SCL 计数寄存器。`muyukbd` 仍为 1.0.0.1。

## 硬件依据

- `Resources/DTBs/muyu.dts` 的 `i2c@a8c000` 位于 QUP0 SE3，跨度 `0x4000`，GIC SPI 356 对应 ACPI 中断 `0x184`。SDA/SCL 在 GPIO 12/13。`nanosic@4c` 的 7 位地址为 `0x4C`。主线 `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` 在 `&i2c3` 使用相同地址。原厂为 1 MHz，此诊断采用主线的 400 kHz。
- 本地原厂 OS4.0.4.0.XOYCNXM 的 `nanosic_driver.ko` 中 `Nanosic_i2c_read` 在 `0x73a0` 至 `0x73f8` 将设备地址低字节写入第一条单字节消息，第二条为读消息。`Nanosic_i2c_read_handler` 的 `0x8e14` 指定 68 字节。`i2c-msm-geni.ko` 的 `geni_i2c_clk_map` 记录 400 kHz 对应分频 2、高 7、低 10、周期 24。`ClockDxe.efi` 的五个分支描述共同指向 `0x152008`，掩码合计 `0x023C0000`。只检查现有时钟投票，绝不改写或撤销 SPI4 共用的投票。
- 原厂 IRQ、复位、状态、休眠分别为 GPIO 116、127、128、98。主线为 15、8、10、11，后三个还落在原厂保留范围。两份树对 L22B/L23B 电源的命名和用途也有差异。此包不操作 GPIO、TLMM、PMIC、中断路由或时钟控制器，不扫描地址，不接管 DMA/GSI。供电、引脚、时钟和控制器独占权需要在固件交接时满足。仅从状态寄存器无法证明供电和所有权。
- `novatek,pen-support` 位于 SPI4 的 `novatek@0`。原厂 O81 天马和华星配置都启用笔并列出 40×12 和 8×60 的矩阵。参考代码 `uke-pen` 的离线解析测试仅能确认其算法，仍需 muyu 实际笔帧及蓝牙侧验证。
- 原厂 ODM `etc/sensors/config/sm8635_*.json` 中 SoC 642 的 SSC 配置与 `muyu-mainline-ref/docs/STATUS.md` 及 `uke-sensors` 的 ADSP 路线一致。`bus_type=0` 的 `bus_instance` 和 `slave_config` 分别为 QMC630x `1/0x2C`、SX937x `1/0x24`、STK3BCX `4/0x48`、SIP1328 `7/0x5B`，最高速率均为 400 kHz。LSM6DSO 为 `bus_type=1`、实例 3、片选 0。以上是固件配置，不能据此断定每个器件均已装配，也不能把 SSC 实例号当作 Windows AP 侧控制器号。
- I²C0 和 I²C12 有背光，I²C0 另有 USB-C 复用器，I²C8 供前摄，I²C11 供四路功放。此包不占用这些控制器。

## 本地构建与离线检查

使用与 `build_muyu_spi.ps1` 相同的 WDK 及 SDK 10.0.26100.0 和 MSVC 链接器。默认读取 `pe-work/uke-ref` 中固定提交 `7051f4a6` 的 MIT 源码快照并核对清单及各文件哈希。仅复用 `uke-qup-i2c` 的硬件辅助函数和 `uke-kbd` 的协议解析，保留 MIT 声明。默认生成未签名的包。需要签名时给构建脚本传入 `-SignThumbprint`，使用目标测试 PE 已信任的现有证书。

```powershell
.\tools\build_muyu_i2c.ps1 -OutDir .\pe-work\thp13\i2c-guard
.\.venv\Scripts\python.exe -B .\pe-work\i2c\verify.py --build .\pe-work\thp13\i2c-guard
```

本地验证脚本使用 `pe-work/i2c/stock` 中提取的原厂模块和配置，及 `pe-work/adk-diag/verified` 下的离线 WinPE。`evidence.json` 仅记录配置值与模块哈希。`test_bus.c` 测试地址、只读时序、FIFO、状态恢复和报告类型。共用的 `test_gclk.c` 用模拟 ACPI 和 MMIO 验证资源布局、两轮查询、掉票和映射清理。脚本在输出目录编译当前 DSDT 的副本，核对未签名包。

## 集成与真机验证

1. `I2C3` 的 `_CRS` 必须仅含读写引擎 `0x00A8C000 + 0x4000`、只读分支 `0x00118284 + 0x48` 和独占电平中断 `0x184`。共享窗口由 ACPI 提供，控制器不声明也不映射 `Q0CB` 或 `Q0VR`。旧版五资源布局会被拒绝。保留 `MYUI0003` 和子设备 `MYUK0001`。
2. THP19 的 `muyu-pe-init i2c` 重新核对控制器绑定。旧 PE 仅在具备签名和加载条件的平板临时系统中手动加载控制器。

```bat
drvload muyui2c\muyui2c.inf
reg query HKLM\SYSTEM\CurrentControlSet\Services\muyui2c\Parameters
```

3. 在 `muyu-i2c.log` 确认 `ClockStatus3` 和 `ClockResult3` 同时存在且为零、`XoMask3` 非零。若任一读数缺失或异常，停止测试。PnP 成功只代表控制器已启动。`ProbeStatus` 和 `Result` 在获准的单帧操作时记录。`Result` 的十进制值 1、2、3 表示投票不足或共享分支异常、本地分支关闭、XO 或现有时序不符。4 到 8 表示协议不符、FIFO 不可用、忙、FIFO 参数异常、总线线路或输出状态异常。14 和 15 分别为 GCLK 查询失败和映射失败。
4. 仅在已确认键盘供电、固件交接、正确引脚配置及独占权的测试机上继续。第二阶段会临时改写 SE3 本地寄存器并发出一条 `W 0x4C + repeated START + R 68`。`ArmOnce` 默认为零，首次符合要求的请求先清零再执行。下面最后一条命令清除目标未成功打开时可能遗留的许可。

```bat
reg add HKLM\SYSTEM\CurrentControlSet\Services\muyui2c\Parameters /v ArmOnce /t REG_DWORD /d 1 /f
drvload muyukbd\muyukbd.inf
reg add HKLM\SYSTEM\CurrentControlSet\Services\muyui2c\Parameters /v ArmOnce /t REG_DWORD /d 0 /f
reg query HKLM\SYSTEM\CurrentControlSet\Services\muyui2c\Parameters
reg query HKLM\SYSTEM\CurrentControlSet\Services\muyukbd\Parameters
```

5. 完整帧要求 `SequenceStatus=0`、`Received=68`、`ReadStatus=0`、`Bytes=69`、`HeaderValid=1`，长度均为十进制。`ReportTypes` 是位掩码，1 为键盘、2 为鼠标、4 为触控板、8 为消费控制。零表示未识别到对应输入报告。不会保存具体键值或帧内容。`Result` 9 至 13 分别表示 NACK、传输或配置回读错误、超时、短帧和无法停止。超时后只做有限次取消和中止。若控制器仍忙，保持中断屏蔽，停止写寄存器并冷启动，禁止连续重试。
