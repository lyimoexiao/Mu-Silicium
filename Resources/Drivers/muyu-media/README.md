# muyu Windows ARM64 音频与相机

已提供四颗 AW88261 的 Windows ARM64 KMDF 只读诊断包和独立 SSDT。尚未实机验证。诊断设备只提供芯片 ID，不注册播放、录音或相机端点。音频事务和图像处理仍在独立静态库内。诊断包不链接功放配置、相机表、ADSP 协议或 GENI 控制器代码。

## 本地构建

在仓库根目录执行以下命令。

```powershell
.\tools\build_muyu_media.ps1
```

使用 x64 Python 3.10 以上版本及 `pefile`、LLVM、MSVC 链接器、WDK/SDK 10.0.26100.0、KMDF 1.33 和仓库自带的 `dump.erofs.exe`。脚本优先选择仓库 `.venv`，支持 `-LlvmBin`、`-Wdk`、`-Sdk`、`-Python` 和 `-Linker`。ARM64 使用 `/W4 /WX`。构建只运行 x64 离线测试，不装载驱动。

| 输入 | 用途 |
| --- | --- |
| `Resources/DTBs/muyu.dts` | 原厂总线、端口、IRQ、供电、SMMU 与相机资源 |
| `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` | 交叉核对复位、供电、CSI 连接与音频路由 |
| `muyu-mainline-ref/kernel/patches/0006-*`、`0008-*` | 功放时序、两颗传感器的模式、曝光、增益和启动时序 |
| `muyu-mainline-ref/device/audio/ucm2/Xiaomi-muyu/HiFi.conf` | Linux 双声道采集路径 |
| `muyu-firmware/odm_a.img` | 只读解析 ACF、Forte ACDB、PAL、后端和混音器 XML，核对前后摄模组 |
| `pe-work/uke-latest` | 使用提供的 `f995398` 快照中的 AudioReach 序列化、应答与清理函数，校验清单、源码、头文件及 MIT 许可的 SHA-256 |
| `Resources/Drivers/muyu-spb/spb_bus.c`、`uke-qup-i2c` | 在 x64 模拟中使用控制器的 `MuyuTarget`、`MuyuAllowed` 和 `MuyuEnabled` 检查实际请求 |
| `pe-work/adk-diag/verified/Windows/System32` | 离线核对 ARM64 WinPE 模块是否导出驱动与工具所需的符号 |

`pe-work/media-next/` 内的 `muyu-media.lib` 供 ARM64 驱动链接。`board.json` 保留原厂与主线对照数据，`sensor-tables.json` 保留指令顺序和延时。`verify-arm64.dll` 和 `media-test.dll` 只用于验证。`link_test.c` 仅为链接测试提供入口符号，不在静态库中。生成的头文件、静态库和测试 DLL 含本机原厂数据和主线配置表，保留在本地工作目录。构建目录中另有 `uke-LICENSE.txt`。

## 四路 AW88261 手动诊断

构建产物均在 `pe-work/media-next/` 下。

| 路径 | 用途 |
| --- | --- |
| `media.asl`、`media.aml` | 独立 SSDT 参考及编译结果。主 DSDT 已含 AWID 时不要再加载该 SSDT |
| `build/manual/muyuawid/` | 未签名的 `muyuawid.inf`、`muyuawid.sys` 和 `muyuawid.cat` |
| `build/manual/aw-query.exe` | ARM64 控制台工具，默认只查看缓存 |
| `build/muyuawid-arm64-unsigned.zip` | 上述驱动包和查询工具，ACPI 片段单独保留 |
| `build/aw-evidence.json` | 主表检测结果、连接描述符、模拟统计、导入表和各产物 SHA-256 |

已有构建产物时，在仓库根目录运行 `.\.venv\Scripts\python.exe -B .\Resources\Drivers\muyu-media\verify_aw.py` 可独立重验。默认只核验已有未签名包，不生成新 ZIP。完整构建脚本显式传入 `--bundle`。签名及投放由外部流程完成。

验证器编译主 DSDT 的本地副本，根据 iASL 命名空间查找 `\_SB.AWID`。已存在时，`already_present` 为 `true`，`awid_count` 必须为 `1`，`baseline` 和 `combined` 的 AML 哈希必须相同。未找到时，只在副本中加入 `Device (AWID)`，不合并相机模板。两种情况都反汇编并检查专用 HID、IC11 依赖和独占连接。发现错误路径、重复 ID 或资源不匹配时验证失败，不自动覆盖现有节点。

SSDT 只实例化 `\_SB.AWID`，专用 ID 为 `ACPI\MYUM0001`。主表已有 `IC11`（`MYUI000B`）和 `I2C8`（`MYUI0008`）。AWID 通过 `_DEP` 依赖 IC11。INF 只匹配 AWID，设备类为 System。`FCMR`、`CCIR`、`PHYR` 仍是未绑定的资源模板。前摄 OV32D40 缺少 PM8010N L5/L2/L6 电源稳定、MCLK4 运行和 GPIO3 已释放复位的证据。当前诊断设备没有访问 I²C8 的路径。

**实机前提**　必须已有适用的 ACPI、可加载驱动的目标测试环境和配套 `muyuspb` 控制器。当前包未签名。先独立确认 L11B、四路复位、引脚、时钟和独占权。控制器的 `EnabledBuses` 默认是 `0`，IC11 对应位为 `0x800`。未获确认时保持关闭。客户端不会设置该值，也不会操作电源、GPIO、时钟或 MMIO。控制器为完成组合读取会操作自己的 GENI 传输引擎。

驱动准备阶段只向 Resource Hub 查询元数据。四个连接 ID 均须非零且唯一，地址须覆盖 `0x34` 至 `0x37`。仅接受含 `\_SB.IC11` 或 `\_SB_.IC11` 完整路径的 36 或 37 字节应答，要求 I²C v2、400 kHz、7 位地址、控制器发起和独占。控制器还接受 26 字节的省略路径格式，客户端因无法独立核对总线而拒绝它。资源不符时启动返回 `0xC0000182`，不会尝试按枚举次序猜测地址。

在符合上述前提的测试目标上，由管理员或 SYSTEM 运行 `aw-query.exe --probe` 才会发起探测。每次 PnP 资源准备周期只允许一次，失败同样消耗这次机会。再运行 `aw-query.exe` 只读取缓存，尚无报告时返回不可用。重复 `--probe` 返回 `0xC0000184`，工具仍可显示旧报告并以非零状态退出。队列在 `PASSIVE_LEVEL` 顺序执行，不接受调用者传入的地址、寄存器或数据。

程序先独占打开全部四个目标，任一失败即释放已经打开的目标并跳过所有传输。每路只允许一笔 `IOCTL_SPB_EXECUTE_SEQUENCE`，选择字节 `00` 后以重复起始读取两字节，零延时，100 ms 超时。`00` 只选择 ID 寄存器，后面没有寄存器值。Linux v6.17 的 `sound/soc/codecs/aw88261.h` 定义 `AW88261_ID_REG` 为 `0x00`、`AW88261_CHIP_ID` 为 `0x2113`，同目录 `aw88261.c` 指定 8 位寄存器和大端 16 位值。此处只接受传输总数为 3 且返回 `21 13` 的完整成功应答。

`attempted`、`matched`、`open-failed` 从低到高四位依次对应左上、左下、右上、右下。`attempted` 表示客户端已提交请求，不能据此断言总线上有波形。`ID=----` 表示没有有效的完整读数。探测 IOCTL 返回真实失败状态，报告 IOCTL 独立返回 84 字节缓存。只有四路均匹配且本次命令成功才退出 `0`。退出 `1` 表示设备或报告不可用，`2` 表示参数、报告格式或输出错误，`3` 表示探测失败或四路未全部匹配。

| NTSTATUS | 含义与处理 |
| --- | --- |
| `0xC000000E` | 控制器报告 NACK，记录失败后继续下一地址 |
| `0xC0000186` | 若收到完整 3 字节则为型号不符，保留实读 ID 并继续。底层直接返回该错误时停止 |
| `0xC0000022` | 访问被拒绝，检查控制器授权，立即停止 |
| `0xC00000A3` | 控制器未就绪或已锁止，立即停止 |
| `0xC000009C` | 传输计数不符或控制器报告短读，丢弃 ID 并停止 |
| `0xC00000B5` | 超时或总线卡死，含正值 `STATUS_TIMEOUT` 的归一化结果，停止且不重试 |
| `0xC0000185` | FIFO、传输错误或未知非零成功类状态，立即停止 |
| `0xC0000120` | 请求取消，或该路没有执行。用 `attempted` 和 `open-failed` 区分 |

其他负值错误原样返回并停止。后续致命失败优先于此前的 NACK 或型号不符。控制器最近一次 `ResultB`、`StatusB` 不能代替逐路报告。`verify_aw.py` 在构建目录编译主表副本并检查诊断信息增量，从实际 AML 提取连接。`test_aw.c` 用 WDK 结构模拟 Resource Hub、WDF 请求和 SPB 完成状态，`test_awquery.c` 模拟命令行工具的系统调用。模拟读数不能证明硬件已供电或已识别。

## 音频接入

| 硬件 | 已核对的配置 | 仍需验证 |
| --- | --- | --- |
| 四颗 AW88261 | I²C11，400 kHz，`0x34` 至 `0x37`，顺序为左上、左下、右上、右下。复位 GPIO 30、149、123、124，IRQ 47、69、31、129 | L11B、复位、逐颗 ID、静音、保护、校准和 PLL 状态 |
| 扬声器播放 | Forte `0x4433`，VA TDM 主接口，48 kHz，4×32 位，四个时隙，SD1 | ADSP 时钟、声道与实际功放槽位，静音 PCM 后至少按主线延时 10 ms 再检查锁定 |
| 模拟耳机 | `0x43B2`，RX0 双声道，按后端选 48 kHz、16 位。PAL 的 24 位请求另存于 `board.json` | WCD9395、SoundWire RX、耳机检测、Type-C 模拟附件控制权 |
| 麦克风 | `0x43AD` 单声道 DEC2、`0x459B` 单声道 DEC0 和双声道 DEC0/1，TX3，48 kHz、16 位 | DEC2 只是原厂双麦路径的一部分。需核实实际 ADC、偏置、SoundWire 运行时路由和采样 |
| 主麦克风 DEC5 | 原厂 `main-mic` 为 AMIC3、ADC3、SWR_MIC8、DEC5，双麦路径另用 AMIC5 | 本机 ACDB 中尚无对应单通道 `0x20` 校准证据。`MuyuInternalDec5` 暂不生成命令 |

`MuyuWcdChannel` 输入原厂 DTS 中 SoundWire 从设备的两个 `reg` 单元及静态通道标签。返回默认映射。混音器可以动态重新分配目的端口，不能把表里的默认值作为实时路由。WCD 的 LPASS GPIO12 与 I²C0 `0x0E` 的 USBSS GPIO119 是两个复位信号。模拟耳机、耳麦和 USB Host 共用 Type-C，必须先确认附件状态和复用器所有权。数字耳机走 USB Audio，`MuyuUsbHeadset` 不生成 WCD 命令。

`MuyuReadSpbIdentity` 在 `PASSIVE_LEVEL` 只发送寄存器选择与读两个字节的组合请求。调用者负责验证已连接的 WDF 目标、设备地址、供电、复位和独占权。不能用 I²C3 的键盘控制器访问 I²C8、I²C11 或 CCI0。`MuyuAmplifier` 返回经过校验的原厂 Music 配置和监控记录。直接逐项写入 ACF 会绕过功放状态与保护流程。

音频事务按以下顺序集成。

1. 当前 `muyu-adsp` 只读观察 SMEM。先接通 SM8635 的 ADSP、资源仲裁、GPR 请求应答、时钟投票和 SMMU，分配专用且已映射的 DMA 内存。图和模块实例编号沿用参考实现，同一方向只允许一个活动图，分配前检查冲突。
2. 通过 `MuyuAudioPacket` 分别打开并配置设备图、流图，播放另配共享内存格式。每个请求保存原包，用 `MuyuAudioAccepted` 校验完整回包，只有成功应答才推进阶段。
3. 每条流独占一个清零的 `MUYU_AUDIO_RING`，由调用者串行访问。`MuyuAudioRingMap` 接受已授权的 DSP 地址和精确的 4 KiB 向上对齐长度，不建立实际映射。八个 10 ms 周期对应扬声器 61440 字节、立体声 16384 字节、单声道 8192 字节。令牌须严格递增。收到有效句柄后依次 Prepare 设备和流、Start 设备和流。
4. `MuyuAudioRingSubmit` 返回待发送的包。通过 `MuyuAudioRingReply` 确认映射、收发和解除映射。遵循 AudioReach SPF 的 `payload_media_fmt_pcm_t`、`apm_memmap_api.h`、`wr_sh_mem_ep_api.h` 和 `rd_sh_mem_ep_api.h`。当前仅接受无元数据的完整 V2 回包。录音使用核验后的 `dataBytes`，时间戳不作为数据偏移。
5. 结束或回滚时先静音并停止提交，按已确认的阶段调用 `MuyuAudioCleanupPacket`。流先于设备停止及关闭。只有图关闭、缓冲区归还后才可请求解除映射。丢包、超时、DSP 报错或拒收会保留未决状态，资源所有者须确认 DSP 已停止访问才能回收内存。库不会主动重置 DSP。
6. 最后连接 PortCls/WaveRT。先用静音数据核对时钟和每个完成包，再逐路低音量验证扬声器，单独检查耳机插拔、录音和休眠恢复。

## 相机接入

| 项目 | 后摄 S5KJN1 | 前摄 OV32D40 |
| --- | --- | --- |
| 总线 | CCI0 Master 1，7 位 `0x10` | I²C8，7 位 `0x10`，原厂节点写作 `0x20` |
| ID | `0x0000` 读 `0x38E1` | `0x300A` 读 `0x5632` |
| 时钟与复位 | 19.2 MHz MCLK0，GPIO64，复位 GPIO14 | 19.2 MHz MCLK4，GPIO68，复位 GPIO3 |
| PM8010N | L4、L1、L3，GT9764 另用 L7 | L5、L2、L6 |
| CSI | CSIPHY1，四通道，857.6 MHz，GRBG | CSIPHY4，四通道，842.4 MHz，BGGR |
| RAW10 模式 | 4080×3060、4080×2296、3840×2160 | 3264×2448、3264×1836 |

1. 接入 PM8010N 和共享上游电源后，按主线顺序保持复位、启用三路电源并等待 5–6 ms、开启 MCLK 并等待 10–12 ms、释放复位并等待 20–25 ms。`MuyuCameraSupplyMatch` 仅比对调用者报告的 L1 至 L7 设定值，检查所选传感器的三路电源。L1 原厂标称 1050000 µV，主线按 8000 µV 步进设为 1056000 µV。该接口不判断实际电压、稳定性、上游电源或对焦马达。
2. 前摄使用已验证的 I²C8 目标，后摄需要 CCI0 Master 1 事务提供者。`MuyuCameraPlan` 校验总线、7 位地址、实读芯片 ID、时钟与分辨率。`MuyuCameraControls` 仅接受库返回的计划指针，输出三个大端传输，容量单位为 `MUYU_CCI_TRANSFER` 元素。后摄曝光为 16 位，前摄为 24 位。按 prepare、init、format、控制参数、streamOn 的顺序处理，保留重复寄存器及延时。该库不发送写入。
3. 开流前接通 CAMCC、四通道 CSI、IFE 与 SMMU。原厂 IFE 的 `iommus` 参数是 `0x800 0x20`。CCI0、CSIPHY1、CSIPHY4 的 GSI 分别为 `0x1CA`、`0x1FE`、`0x9A`，均为上升沿。停流后等待 DMA 空闲，按复位、时钟、电源的顺序释放。硬件状态不明时保留 DMA 资源。
4. `MuyuPreview` 仅转换完整的打包 RAW10 帧，输入 stride 单位为字节，输出是宽高各减半的连续 NV12。尚无实机 ISP 校色、自动曝光、自动白平衡、自动对焦和 AVStream 接入。先验证单摄单帧，确认 Bayer、有效区、stride 和 DMA 回收后再测连续帧和前后摄切换。

## 与 uke 的差异

已将 `pe-work/uke-ref` 和 `pe-work/uke-latest` 的 15 个相机文件逐一与新清单对比，内容一致。参考中的 OV13B10、OV08D10 和 FS19xx 均与 muyu 硬件不同。`pe-work/uke-efi/Platforms/Xiaomi/ukePkg/Acpi/UkePeripherals.asl` 中 `AUD0`、`CAMR` 的 ID、依赖、GPIO79/160 和 CCI0 电平中断不能直接移植。新音频事务代码可复用，但硬件访问与电源投票须由 muyu 的资源所有者实现。
