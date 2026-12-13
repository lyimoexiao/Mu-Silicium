# muyu ARM64 GPR 音频会话

`muyu-gpr.lib` 为已取得硬件资源的 KMDF 客户端提供 AudioReach 控制和 PCM 环形缓冲收发。它需要现有 `muyu-media.lib`、一个主动 ADSP 传输目标，以及负责设备、映射和生命周期的所有者。当前只有离线验证。库不安装设备、不创建音频端点、不操作寄存器、不切换 USB、不写功放，也不修改 ACPI。

## 独立构建

在仓库根目录用 PowerShell 7 执行以下命令。

```powershell
& .\Resources\Drivers\muyu-media\gpr\build.ps1
```

使用仓库 `.tools` 下的 LLVM 和 x64 ASan 运行库、MSVC C 运行库、WDK/SDK 10.0.26100.0、KMDF 1.33、`.venv` 的 Python 与 `pefile`、`pe-work/emu-lib` 的 Unicorn。脚本接受 `-LlvmBin`、`-Wdk`、`-Sdk`、`-Python`。依赖 `pe-work/uke-latest` 的 `f995398` 快照和 `pe-work/media-next` 下已有的 `muyu-media.lib`、`muyu_generated.h`、`board.json`。输入哈希不符时停止，升级输入时要重新核对协议和板级证据。脚本不会调用原媒体打包脚本。

| `pe-work/media-next/gpr/` 内的文件 | 用途 |
| --- | --- |
| `muyu-gpr.lib` | ARM64 会话和 KMDF 传输封装。与已有 `muyu-media.lib` 一起链接，使用 `session.h` 和参考树的 `drivers/common/include` |
| `link-check.dll` | 强制链接九个函数，检查 ARM64 原生子系统和导入表，无入口 |
| `gpr-test.exe`、`gpr-checked.exe` | x64 模拟传输和 WDF 目标测试，后者对会话、媒体和协议源码启用 ASan 与 UBSan 陷阱，WDF 模拟对象单独编译 |
| `emulated.dll` | 在 Unicorn 中运行 ARM64 静态库的会话代码，链接原有媒体库，使用模拟的 WDF 系统调用和 ADSP 对端。没有外部导入 |
| `inputs.json`、`evidence.json` | 输入、输出摘要，主 ASL 和现有驱动源码的只读检查，导入表与测试结果 |
| `test.log`、`sanitizers.log` | 正常和带检测的两轮输出，应逐行相同 |

模拟使用参考树的 `UkeGprEncode` 和 `UkeGprDecode`。测试核对图实例和请求字节、乱序完成、双向流、部分录音、重复完成、拒绝、超时、回滚、资源变化和令牌耗尽。模拟结果只能证明受测代码在这些输入下的行为。测试 DLL 和 EXE 不用于设备部署。

## 当前占用和硬件证据

- `Silicium-ACPI/Platforms/Xiaomi/muyu/DSDT.asl` 中 `MYUA0001` 只有只读 SMEM。`muyu-adsp/muyuadsp.c` 只提供观察报告。另一个离线 GLINK 模型只实现 QRTR 和 PMIC。两者均不能作为这里的主动目标。EFI 交接、IPCC、GLINK 收发、取消和远端复位需要统一管理。
- `MYUM0001` 的 AWID 已独占 `IC11` 上的 `0x34` 至 `0x37`。`muyu-spb/spb_bus.c` 对四个地址只允许 ID 读取，并拒绝 `I2C0` 的 `0x0E` USBSS 目标。不要另建一组同地址的 ACPI 连接，或把已读出 ID 当成功放已就绪。后续可由同一个受控硬件所有者承接诊断和播放，先解决现有连接的归属。
- `Resources/DTBs/muyu.dts` 的 `qcom,gpr` 使用 `adsp_apps` 和 20 个 512 字节 intent。原厂 `qcom,msm-audio-ion` 与 `muyu-mainline-ref/sm8650.dtsi` 的 `q6apm` 都指向两组音频 SID。`muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` 可交叉确认四个 AW88261、WCD9395、RX0 和 TX3。
- 主线扬声器后端写作 `QUINARY_MI2S_RX`。此库沿用 `board.json` 中原厂 Forte `0x4433` 的 VA TDM 四时隙配置。该差异需要在 muyu 实机核对引脚、位时钟和时隙。模拟不确认走线。模拟耳机使用后端的 16 位格式，PAL 的 24 位请求尚未验证。
- `verify.py` 的 `source_inspection` 记录核对当时的 ASL 和源码模式及摘要。它不读取运行时 PnP 状态，不能授予硬件访问权。

## 路由与资源

`MuyuGprPlan(route)` 返回只读计划，包含资源、端口、48 kHz PCM 格式、周期和映射长度。缺少单路校准依据的 `MuyuInternalDec5` 和应由 USB Audio 管理的 `MuyuUsbHeadset` 返回空指针。每条流有八个 10 ms 周期，尾部页对齐余量不参与传输。

| 路由 | 后端 | 声道 × 位深 | 周期字节 | 映射字节 |
| --- | --- | --- | ---: | ---: |
| `MuyuSpeakers` | `0x4433` VA TDM | 4 × 32 | 7680 | 61440 |
| `MuyuWiredHeadphones` | `0x43B2` RX0 | 2 × 16 | 1920 | 16384 |
| `MuyuInternalDec2` | `0x43AD` TX3 DEC2 | 1 × 16 | 960 | 8192 |
| `MuyuHeadsetDec0` | `0x459B` TX3 DEC0 | 1 × 16 | 960 | 8192 |
| `MuyuUcmStereo` | TX3 DEC0/1 | 2 × 16 | 1920 | 16384 |

单个会话允许一条播放流和一条采集流。各方向的 `instances` 含 `GprInstanceCount` 个 ID，依次为流子图、设备子图、流容器、设备容器、设备模块和三个流模块。编号取自实际生成的请求，沿用参考协议选择，须在发送前向全局所有者预留。

| 方向 | 本地端口 | 子图 | 容器 | 模块 |
| --- | --- | --- | --- | --- |
| 播放 | `0x2010` | `4011, 4012` | `5011, 5012` | `6111, 6011, 6012, 6013` |
| 采集 | `0x2020` | `4021, 4022` | `5021, 5022` | `6211, 6202, 6203, 6204` |

表中编号均为十六进制。参考 ADSP 自检使用 `0x2000`。`GPR_XCHG` 可以按目标端口和令牌查找控制应答，`GLINK_RECV` 会取出通道队首。必须独占 `adsp_apps` 的原始接收队列，或由统一代理向本会话提供等价的专用队列。发现其他原始读取方时拒绝接入。不可抢占 PMIC、QRTR 或其他 GLINK 通道。控制 IOCTL 只返回源域，目标域和原始头的核验必须在传输提供者解包前实现。

## 所有者接口

所有入口在 `PASSIVE_LEVEL` 的串行工作线程使用，回调必须同步完成。锁被占用或回调重入返回 `GprBusy`。`MUYU_GPR` 包含传输工作区，使用清零的非分页上下文，避免放在内核栈。外部传入的缓冲和指针必须有效并保持稳定，不能将用户态指针原样传入。

`MUYU_GPR_OWNER` 仅返回 `1` 表示成功。`GprCheck` 收到已清零的 `MUYU_GPR_GRANT`，其他动作的 `grant` 都为空指针。所有者以 `generation` 和 `resources` 识别通道或方向，复制所需字段，不保留临时 `claim` 指针。

1. `GprPin` 必须原子取得整组资源。失败时不留下部分占用。`GprAppsChannel` 需预留两个本地端口、专用收包权、无残留的队列和有效的目标引用。方向请求使用 `MuyuGprPlan` 的全部实例、时钟、端点和授权映射。共享资源在双向流存在时按引用管理。成功取得播放资源时保持静音。
2. `GprCheck` 在请求前后检查同一代次。`held` 必须覆盖申请位，`foreign` 列出冲突占用。所有者还要检查远端重启、队列溢出、目标移除、时钟和物理路由。`foreignInstances` 和 `foreignCount` 列出其他客户端持有的设备图和模块等编号。`matches` 与 `foreignInstances` 指向所有者维护的稳定快照，不能指向回调的栈。未知或不完整时拒绝确认。
3. `mapped` 必须逐项匹配请求的 CPU 地址、DSP 地址、长度和唯一分配标识。两端均按 4096 字节对齐。沿用 Q6APM 的 SID 标签约定，DSP 地址为 `(1ULL << 32) | iova`，要求整个区间落入 `[0x110000000, 0x120000000)`。映射必须已由所有者建立并保证 DMA 相干和物理页独占。库不分配内存、不把物理地址当 IOVA，也不创建页表。
4. `matches` 与 `count` 是实际生效的 SID、忽略位掩码和翻译域快照，包含所有可能匹配的外部条目。`0x1001/0x80` 可拆成 `0x1001`、`0x1081` 两个精确匹配，另需 `0x1061/0`。三者必须各覆盖一次且指向同一非零 `domain` 标识。过宽、缺失、重复、域变化或双向不同域均被拒绝。`domain` 为所有者分配的稳定标识。
5. AWID 占用时报告 `GprAwDiagnostic`。USB 主机或设备占用时分别报告 `GprUsbHost` 或 `GprUsbDevice`。模拟耳机和耳麦要求同一个非零 `accessory` 连接代次，拔插后代次必须改变。SoundWire、模拟开关、供电和麦克风偏置需由实际所有者确认。
6. `GprMute` 确认硬件静音，失去访问权时只允许通过仍有效的安全路径处理。失败会记录 `muteFailed` 并冻结。`GprAudible` 在首次静音周期已完成后逐次确认非静音播放许可。扬声器还要求 `protectedAmps`、`lockedAmps` 均为 `0xF`，并且本次静音 PCM 启动后实测 `silenceMs` 至少 10 ms。四路位顺序同 `board.json`。校准、音量限制、保护监测与硬件紧急静音由所有者负责。
7. `GprRelease` 成功才可认为资源归还，失败时所有者继续保留资源。`GprResetConfirmed` 由所有者确认旧代次的 DSP 和 DMA 已完全停止、队列隔离且可安全回收。单次超时或 EFI 的启动成功日志都不能提供该保证。

## 调用顺序

1. `MuyuGprAttach` 接收 `MuyuGprWdfIoctl`、已打开的 `WDFIOTARGET`、所有者回调、上下文、递增代次和上次令牌。也可提供满足同一 ABI 的传输代理。先检查 `GET_STATUS`，再向 ADSP 域 2、APM 端口 1 查询 `GET_SPF_STATE`，只有状态为 1 才继续。IOCTL 实现须返回真实 NTSTATUS 和完整的输出长度。上层需要安全地取消工作，不能在同一串行队列内同步等待自己。
2. 用 `MuyuGprPlan` 的精确长度取得映射，调用 `MuyuGprStart`。它检查资源和 SPF，播放先静音，清零映射，打开并配置两个子图，映射环形缓冲，再逐项 Prepare 和 Start。已有方向冲突、CPU 或 IOVA 重叠、重复分配、重复 DSP 映射句柄均不可继续。
3. `MuyuGprSubmit` 的槽位为 0 至 7。空数据和零长度用于提交静音或请求采集。普通播放只收完整的交错 PCM 周期，不负责声道重排、增益或限幅。令牌只在成功时返回。`MuyuGprReceive` 可收到任一方向的完成，调用者根据 `route`、`slot` 和 `token` 分发。有采集未决时必须提供可容纳整个周期的独立缓冲。只消费返回的 `bytes`，允许整帧的短录音。
4. `MuyuGprStop` 停止提交并让播放静音。若返回 `GprDraining`，继续取完成再重调 Stop。全部归还后，按流、设备顺序停止并关闭图，最后请求解除映射。双向流都关闭后执行 `MuyuGprDetach`。令牌严格递增，保留最后十个用于双向清理，禁止回绕重用。
5. 仅接收时的 `STATUS_IO_TIMEOUT` 可保留未决槽等待下一次轮询。所有者设置总排空期限，到期、设备移除或链路重置时在串行线程调用 `MuyuGprAbort`。该函数冻结整条会话，不重置硬件或释放 DMA。若正在执行同步请求，先由外部所有者阻止新工作并等待在途调用结束。
6. 明确的 DSP 启动拒绝会回滚已确认的步骤。超时、非法响应、所有权丢失或清理失败可能返回原始错误并设置 `session.frozen`，包括 Attach 未完成的情况。检查 `attached`、`frozen`、`muteFailed`、`error` 及 `cleanupError`。冻结后保留会话、目标和全部映射，等待所有者确认复位，再用 `MuyuGprDetach` 逐项归还。归还失败可重试，不得直接清零会话或释放内存。

## 上板前依赖

先提供可交接且有独占收包权的 ADSP 服务，验证 SPF 往返和失败取消。随后验证 SM8635 的实际时钟投票、相干内存与两条 SMMU 匹配关系。扬声器需统一 IC11 资源归属，完成 AW88261 上电、校准、保护和静音时钟验证。耳机与录音需完成 WCD9395、SoundWire、模拟 Type-C 和偏置路由。最后接入 PortCls/WaveRT，测量端到端延迟、持续播放和采集、拔插、休眠及复位恢复。上述实机步骤尚未执行。
