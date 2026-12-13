# muyu ADSP GLINK 离线库

`glink.c` 和 `routes.c` 在用户态的私有内存中模拟 APPS 端。对端可以是合成帧，也可以是主机测试中的 UKE 协议代码。库没有 SMEM 基址、写回调、IPCC、计时器、PIL、SMMU、设备句柄或 IOCTL。`glink.h` 要求显式定义 `MUYU_GLINK_OFFLINE=1`，并禁止 `_KERNEL_MODE`。产品包只编译原有的 `observer.c` 和 `muyuadsp.c`。

## 从仓库根目录构建

```powershell
& ./.venv/Scripts/python.exe -B -u pe-work/adsp-next/glink/verify.py --build-only
& ./.venv/Scripts/python.exe -B -u pe-work/adsp-next/glink/verify.py
```

第一条命令仅需 Python 和项目 `.tools/llvm-*/clang*/bin` 中的 LLVM。它生成 `pe-work/adsp-next/glink/out/muyu_glink_arm64.lib` 和 `muyu_glink_x64.lib`。单独编译时把两份 C 文件以 C11、`-DMUYU_GLINK_OFFLINE=1 -ffreestanding` 编译为同一目标的对象再归档，保留父目录的 `observer.h`。库没有外部运行时依赖。

第二条命令会重新构建并运行全部验证。需要本地 x64 C 工具链及 ASan、Python `pefile`、`pe-work/emu-lib` 中的 Unicorn、`pe-work/uke-latest` 快照、`pe-work/adsp-next/evidence.json`、本地 `muyu-power`、`muyu-ssc` 与只读观察器源文件。临时测试二进制在本次验证结束时移除。不会运行产品包的构建脚本。`pe-work` 在本工作树中被 Git 忽略，跨工作区复现需另外携带测试目录和参考资料。

## 接管边界

`MuyuGlinkBarriers(&report, efiPmicAttempted)` 可直接读取现有 `AdspReport`。返回位掩码始终含 `GlNoOwnership`。即使 READY、FIFO 空闲、游标都为零，观察器也无法证明 EFI 已注销回调、所有旧 CID 与 intent 都已释放或 Windows 独占此链路。只要 EFI 尝试过 PMIC Connect，包括超时，都应将第二个参数设为真。未看到日志也不能当作授权。

| 标志 | 含义 |
| --- | --- |
| `GlBadReport` | 报告、SMP2P、布局、游标或解析结果不符合离线模型 |
| `GlPriorTraffic` | 发现帧、积压或非零游标，包括已排空的非零队列 |
| `GlRouterSeen` / `GlPmicSeen` | 窗口内识别到 IPCRTR、QRTR、SSC 或 PMIC 路由及日志通道 |
| `GlOtherChannel` / `GlEfiAttempt` | 观察器识别到其他已知通道，或调用方报告 EFI 曾尝试连接 |

该函数只提供诊断。设备报告没有转为可写会话的接口。UKE `f995398` 的 `UkeAdspGlinkInit` 在特定旧游标条件下会调整 TX head 并向一组旧 CID 发 CLOSE。该函数只在 `test_peer.c` 的全新模拟数组上执行。库不会探测旧通道、批量关闭旧 CID 或重置已有队列。

## 模拟调用

```c
static GlSimulation simulation;
const GlLease ssc = {7, GlRouter, 101};
const GlLease power = {7, GlPmic, 102};
GlResult result = MuyuGlinkStart(&simulation, 7, GlAllowRouter | GlAllowPmic);
if (result == GlOk)
    result = MuyuGlinkClaim(&simulation, ssc);
if (result == GlOk)
    result = MuyuGlinkClaim(&simulation, power);
```

1. 每个实验使用一份新分配、全零、生命周期独立的 `GlSimulation`。选择唯一的非零 `Epoch` 和客户端 `Owner`。在交换首帧前为需要的通道各申请一次租约。可只启用 `GlAllowRouter`。本地 CID `0x21`、`0x22` 仅是测试编号。租约用于单线程调用者的路由检查，没有身份认证或跨进程锁功能。
2. 从 `MuyuGlinkDrain` 取出首个 VERSION 并送入模拟对端。将对端的 8 字节对齐字节流用 `MuyuGlinkFeed` 复制进私有 RX。循环 `MuyuGlinkPump`，每次成功处理一个输入帧或一项输出工作。用有界次数循环，遇到 `GlWait` 时补齐输入、读取消息或取出 TX，遇到 `GlFull` 时先释放空间。`Drain` 仅整批交付 TX，建议使用 `GlFifoSize` 字节输出区。所有调用串行执行，输入输出缓冲区与上下文互不重叠。
3. IPCRTR 等待对端 OPEN，PMIC 由本端发起。验证双方 OPEN 和本端 OPEN_ACK 后才收发数据。已知远端 CID 的 INTENT 可早于本端收到 OPEN_ACK，先记录额度。每个通道的 intent 表独立，数字相同也不能跨通道释放。控制消息优先，两个通道的发送轮转，先预留全部分片的空间。没有合适额度时只发一次请求，等待应答和真实额度，不盲目重试。接收端只预告一个本地 intent，额外请求会被拒绝。
4. `MuyuGlinkSend` 接收一条 QMI 请求或 PMIC GET，在私有队列中暂存。仅在 `Drain` 已交付字节后才匹配响应。`MuyuGlinkRead` 取出对应通道的一条消息，小缓冲区不会消费它。之后继续 `Pump` 发送 `RX_DONE_REUSE`，未协商复用时先 `RX_DONE` 再重新预告。每个通道允许一个待响应请求和一个未读消息。
5. `GlConflict` 或 `GlMalformed` 作为 `Pump` 的结果会冻结实例并保留出错帧。未知通道、重复 CID、意外 VERSION、提前完成和不连续分片都不能触发自动接管。仅对确属当前会话且可安全停用的远端 CLOSE 回复 CLOSE_ACK，该 CID 本轮不再复用。`MuyuGlinkStop` 冻结本地状态，不向对端发命令。超时、故障或缺少进展时由测试调用方停止实验，在独立实例和全新模拟对端上重新开始。

## 路由和证据

- `GlRouter` 仅处理 QRTR 服务 400。接收 QRTR v1/v3，发送 v1，要求从控制端口收到一致的 `NEW_SERVER` 后才允许 QMI 请求。使用 UKE 的本地节点 1 和 `muyu-ssc/discovery.h` 的端口 `0x3142`。响应校验源节点、源端口、目标、消息类型及事务号，事务号在同一轮中严格递增。支持 `0x21` 和 `0x22` 指示。服务冲突、匹配的撤销、已绑定节点的 HELLO 或 BYE 会废弃绑定。已编码的请求若仍在 TX 缓冲区则冻结整轮，避免继续交付过期数据。
- `GlPmic` 只接受 `muyu-power/power.c` 中 8 种只读属性 GET，限定 owner 32778、类型 1、操作码 `0x30` 或 `0x32`。读回完整 24 字节，由 `MuyuDecodeGet` 检查返回码和数值范围。UCSI、PAN、SET 和不匹配的属性无法完成请求。该协议没有可用来区分同属性迟到副本的事务号，仍要求先证明旧会话已终止。
- `evidence.json` 的原厂 ADSP FDT 记录 FIFO `0x4000`、MTU `0x1000` 和 IPCRTR 最大一档 intent `8320`。模型将 `4096` 作为发送分片载荷上限，接收按 `8320` 字节消息上限检查。16 字节 FIFO 预留、8 字节对齐、命令编号及控制字段顺序依据 UKE 参考实现。单 intent、32 个远端额度和两条通道是模拟限制。
- `test_model.c` 在 x64 ASan/UBSan 和 Unicorn ARM64 中检查正常及异常状态，额外 20,000 次固定种子帧变异仅在 x64 执行。`test_peer.c` 将 UKE 的主机协议实现当作模拟对端，用项目观察器核对 2 MiB 模拟 SMEM，再用 UKE SSC 编解码器和本地电源编解码器交错执行 256 轮双通道交换。应答内容由测试构造。

尚未覆盖真实 ADSP 固件响应、EFI 交接证明、SMEM 内存屏障和锁、IPCC、真实服务发现时序、QRTR ConfirmRX 流控或 FastRPC。服务通告由测试注入。库不会主动发 QRTR HELLO，不能直接用于系统传感器、充电或 USB 控制。
