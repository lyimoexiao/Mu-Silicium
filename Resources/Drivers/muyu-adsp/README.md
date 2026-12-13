# muyu ADSP 只读诊断

本包用于检查 EFI 启动 ADSP 后留给 Windows 的共享内存状态。`observer.c` 提供不依赖 KMDF 的 `MuyuAdspObserve`，调用方只需提供有序的 32 位小端读取回调和固定长度的 SMEM 视图。它能被动解析已有队列，不能建立新会话、收发请求或为 Windows 枚举音频、传感器、电池设备。实机接管仍待验证。

## 构建和离线复核

从仓库根目录运行以下命令。构建使用项目已有的 LLVM、Microsoft Link、WDK/SDK 10.0.26100 和 KMDF 1.33。验证额外使用本地 Python 环境、7-Zip、iASL、原厂备份和 UKE 参考树。

```powershell
& ./tools/build_muyu_adsp.ps1
& ./.venv/Scripts/python.exe -B pe-work/adsp-next/firmware.py
& ./.venv/Scripts/python.exe -B pe-work/adsp-next/verify.py
```

- `pe-work/adsp-next/build/manual/muyuadsp/` 仅包含未签名的 INF、SYS、CAT。`pe-work/adsp-next/build/manual/adsp-query.exe` 是独立 ARM64 控制台工具。构建不会安装、签名或注入镜像。
- `firmware.py` 从 `../muyu-backup/raw-v2/` 流式读取，核对 A/B 分区、分段摘要和配置，输出 `pe-work/adsp-next/evidence.json`。未复制固件，也未验证厂商签名链。
- `verify.py` 在工作目录的 DSDT 副本上合并 ASL，比较告警与资源，核对 PE 导入、架构和 WDF 绑定。主机测试覆盖损坏布局、部分建链、回绕、并发变化、QRTR v1/v3 和两万次变异。UKE 自带测试会跳过两个可选 UKE 固件文件。`test_interop.c` 另外用真实 muyu MDT 测试其 ELF 解析器，并验证模拟交接前后的 SMEM 和 IPCC 计数不变。UKE 初始化函数仅在主机进程的模拟数组上运行，未链接到 SYS。

## 证据和边界

| 来源 | 核对结果 |
| --- | --- |
| `Resources/DTBs/muyu.dts` 和 `Platforms/Xiaomi/muyuPkg/Library/MemoryMapLib/MemoryMapLib.c` | SMEM 从 `0x81D00000` 开始，大小 `0x200000`，原厂 `no-map`，EFI 保留且不可缓存。APPS 为 0，ADSP 为 2。SMP2P 输入 443、输出 429。 |
| 原厂 DTS 和 `muyu.dsc` | IPCC 基址 `0x00406000`，SPI `0xE5` 对应 GSI `0x105`。APPS 至 LPASS 的 GLINK 和 SMP2P 分别为客户端 3、信号 0 和 2。驱动没有 IPCC 资源或中断处理程序。 |
| `modem_a` 中的 `adsp_dtb.b01` | 内嵌 FDT 的 `/soc/glink/xport-smem-config/edge-01` 指向 APPS，FIFO 为 `0x4000`，MTU 为 `0x1000`。`IPCRTR` 使用 SMEM。反向 `irq-out` 的处理器编号 8 属于 DSP 侧配置，不能当作 APPS 的客户端编号。 |
| `UsbAdsp.c`、`UsbUcsi.c` 和 `Build/muyuPkg/uefipil.cfg` | muyu 检查电源、重叠、镜像配置和 `modem_a`，由 `FULL_ADSP` 依赖 `FULL_ADSP_DTB`。UKE EFI `739df8f` 的 `UkeUsbHostDxe.c` 分别提交两份配置。Windows 不重复调用两者。 |
| 原厂 MDT 和 `muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts` | ADSP 有 55 个程序头、53 个加载段，24 和 53 为零填充。按 EFI 策略计算恰好覆盖 `[0x9D400000, 0xA1900000)`。DTB 链接基址为 `0x9F780000`，依赖 `OverrideElfAddr` 重定位到 `0xA1900000`，实际数据止于 `0xA191AAF8`，上限 `0xA1980000`。这些值只用于离线核对。`dsp_a` 是含动态模块的 Ext 镜像。 |
| `pe-work/thp12/usb-135752/muyu-boot.log` | 最后一次 PIL 和 GLINK 均返回成功，随后 PMIC 连接超时，EFI 记录 `IPCC=0`。这些返回值不足以证明 Windows 接手时 DSP 仍在响应。 |

`pe-work/uke-ref` 与 `pe-work/uke-latest` 的 `uke_adsp_proto.c/.h` 一致。条目 478、479、480 及 FIFO 指针顺序来自其协议定义，尚缺 muyu 实机 SMEM 快照验证。`f995398` 在 `uke_adsp.c` 中轮询等待 `uke-soc-arb`，每 500 ms 重试并记录失败步骤、原始状态和有效结果。当前只读路径无需申请仲裁器的写权限，也不会在仲裁器缺席时退回直接写寄存器。以后的主动传输需要明确唯一的共享资源所有者、EFI 交接状态、IPCC 通知来源和通道协商策略。

## 手动集成和观察

1. 主 ACPI 维护者可将 `pe-work/adsp-next/adsp.asl` 放入 `\_SB` 一次。它只声明 `ACPI\MYUA0001` 和一块只读 SMEM。若其他驱动已声明该范围，请先统一资源归属，避免重复占用。不要将依赖可用 QRTR 或 FastRPC 的外设绑定到这个诊断节点。
2. INF 仅匹配该专用 ID，按需启动。预先放入驱动存储后 PnP 仍可能自动匹配，包应保留在手动诊断目录。现有产物未签名，尚未加载。资源不符或 PnP 拒绝保留内存时没有绕过路径。
3. 后续在已获准运行该驱动的 ARM64 测试环境中，以管理员身份执行 `adsp-query.exe` 并保存标准输出。建议同时保留同一次启动的 EFI 日志。查询工具在 500 ms 间隔内共取四次样本。每次只请求一份 104 字节的固定报告，无任意地址接口。驱动只在读取期间以 `PAGE_READONLY | PAGE_NOCACHE` 映射精确匹配的资源。无后台轮询、共享内存分配、读指针推进、门铃、PIL、SMMU 或 DMA 操作。
4. 比较四次的 `RX head` 和 `TX tail`。变化说明远端可能仍在活动，静止也可能是空闲。`observed` 表示两次采样的布局、状态与游标一致，且看到 READY 和合法双向 FIFO。没有硬件锁，快照可能过时。退出码 0 表示末次观测完成且无解析标志，1 表示打开或读取失败，2 表示输出或 ABI 异常，3 表示末次状态或队列需要检查。

| 报告字段 | 含义 |
| --- | --- |
| `present` | 位 0 至 6 依次为 443、429、478、479、480、`slave-kernel`、`master-kernel`。缺少 429 时不会创建它。 |
| `slave` | 位 0 至 3 依次为 FATAL、READY、HANDOVER、STOP_ACK。FATAL 与 READY 同时存在时保守报告 `fault`，无法据此区分用户域故障和根域故障。 |
| `no-slave`、`not-ready`、`no-glink` | 分别表示缺少入向内核条目、未观察到 READY、已有 READY 但队列不全。仅报告可验证的指针和长度。 |
| `unstable`、`cached`、`bad-*` | 最多三轮前后采样仍不一致、目标条目使用未经验证的缓存布局、或结构检查失败。停止解析，不重置状态。 |
| `opens` | 位 0 至 4 依次为 `IPCRTR`、`PMIC_RTR_ADSP_APPS`、`PMIC_LOGS_ADSP_APPS`、`fastrpcglink-apps-dsp`、`adsp_apps`。只统计当前待处理窗口出现的 OPEN。 |
| `qrtr`、`ssc400` | 只计同方向窗口内已观察到 `IPCRTR` OPEN 的完整单帧 QRTR 和服务 400 的 NEW_SERVER 通告。不重组分片，不导出原始载荷，计数为零无法排除服务存在。 |
| `issues` | 位 0 至 3 分别为帧截断或长度无效、未知命令、达到 64 帧上限、QRTR 不符合支持的格式。 |
