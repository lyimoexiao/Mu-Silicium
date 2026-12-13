# muyu SM8635 视频编解码预检

本包用于判断 UKE `QcomIris 2.6.1.0` 在 muyu 上的前置条件。`vpu-check.exe` 是单独的 ARM64 只读诊断程序。没有编解码驱动安装包，不执行原厂 DLL、不注册服务或 MFT、不打开设备、不发起解码或编码。`evidence.json` 记录离线结果，`deployable` 固定为 `false`。

## 读取报告

在另行获准测试的 ARM64 Windows 环境中，`vpu-check.exe` 输出以下观测结果。它读取本机注册表、当前存在的设备接口和 DOS 链接，对固定路径下的普通文件读取 SHA-256。退出码 0 表示列出的必需观测项通过，3 表示缺失或不匹配，2 表示输出失败。成功也不能证明硬件编解码、固件认证或 DMA 安全。

- `WindowsAtFixedRoot` 要求 Windows 目录为 `C:\Windows`。其他盘符下跳过文件检查，避免把其他系统卷认成当前 Windows。SYS 固定读取 `C:\Windows\System32\drivers\WinUkeFw\fw_video\vpu30_2v.mbn`，日志写入 `C:\Users\Public\winuke_iris.log`。仅将固件复制到 PE 的 `X:\Windows` 无法满足该路径。
- `LiveArbiterInterface` 检查 `{554B4501-534F-4341-5242-000000000001}`。`ArbReady`、`CmdDbArcBound`、`CmdDbBcmBound` 和 `Smmu*` 读取 `HKLM\SYSTEM\CurrentControlSet\Services\uke_soc_arb\Parameters\Diag`。绑定数只给下限，无法证明所需节点已绑定。`SmmuQuarantinedCbs` 缺值只表示未知，非零则提示风险。接口存在也不能保证查询接口 ABI 正确。
- `IrisDosLink` 只查链接名。`NativeMftSHA256`、`MFPlatFile`、`*ComServer`、`*Category` 检查原生视图中的组件、COM 路径和 Media Foundation 类别键。未激活 COM 或加载编解码组件。x86 文件仅在构建时离线检查。

## 关键证据

| 层次 | 离线核对结果 |
| --- | --- |
| 设备与 ACPI | UKE INF 匹配 `ACPI\QCOM0733` 或 `ACPI\UKEV0001`。`UkePeripherals.asl` 的 `VID0` 与原厂 `qcom,cliffs-vidc` 对应，VPU `0x0AA00000 + 0xF0000`，VIDEO_CC `0x0AAF0000 + 0x10000`，SPI 174 对应 GSI 206，电平高有效。`VID0.asl` 仅为 `\_SB` 下的禁用片段，`_STA=Zero`，没有并入主 ACPI。 |
| 固件 | 从 `muyu-firmware/odm_a.img` 的 `/firmware/vpu30_2v.mbn` 读取生产版 `PROD_IRIS3_2P`。检查 ELF32、MBN v7、22 个 SHA-384 表项和 20 个 PT_LOAD 程序头。最高加载段止于 `0x9919B020`，距 8 MiB 保留区上限 `0x9919C000` 还有 4064 字节。`PIL_Reserved` 在平台源码中覆盖完整范围。未验证厂商签名链或实机内存所有权。 |
| UKE 固件对照 | 对现有 `pe-work/gpu/uke.ntfs` 中已知版本的 `vpu30_2v.mbn` 只读校验。所有加载段、程序头、摘要表与 muyu 一致。99 个差异字节都在 104 字节的认证数据区，保留原厂文件。没有将 UKE 固件或 `_unsigned.mbn` 用作替代。 |
| 仲裁器 | `QcomIris.inf` 未声明 `Dependencies`。SYS 实际查询 `{554B4501-534F-4341-5242-000000000010}`，请求版本 1、大小 176 字节。UKE 提供方为 `uke_soc_arb`，其 INF 匹配 `ROOT\UKE_SOC_ARB` 或 `ACPI\UKEARB00`。模拟无接口时共查找 1020 次，累计请求延时 15000 ms，日志为 `IRIS_ARB_CONNECT: st=0xC00000A3 ch=0`，未映射 VPU，却仍将启动请求状态写为成功。 |
| 资源 | 模拟显示 SYS 还直接映射 GCC `0x00132000 + 0x1000`、APPS SMMU `0x15000000 + 0x2000` 和仲裁器返回的上下文页。它请求 `mmcx.lvl`、`mxc.lvl` 各 256 及 `MM1`、`CN0` 各 `(0,1)`。UKE 的模拟投票通过，真实 CmdDb 和共享电源域仍待验证。 |
| DMA | SYS 申请 Stage-1 LPAE 主 SID `0x1940`，IOVA `[0x25800000,0xE0000000)`，把 `0x1947` 绑定到同一上下文。原厂像素窗口 `[0x100000,0xE0000000)` 更大。安全 SID `0x1944`、`0x1941/4`、`0x1943` 不包含在这次绑定中。原厂 ACTLR 条目为 `0x103`，驱动也检查该值。 |
| 用户态 | 原 INF 只复制 SYS、原生和 x86 MFT 并创建内核服务。两 DLL 都带 COM 注册导出和动态 MF 函数名称。原生 DLL 包含 ARM64X 元数据，组件显示名含 SM8550，INF 和 SYS 标记 SM7675。两份媒体类型表均列出解码输入 H264、HEVC、VP90、AV01，输出 NV12、P010，编码输入 NV12、IYUV、I420、P010，输出 H264、HEVC。表项无法证明硬件支持。GPU 共享缓冲区另有 `\Callback\Adreno740GemDmaBuf`，无法据此判定普通内存路径也必须依赖 GPU。 |

## muyu SMMU 候选仲裁器

`arbiter.py` 核对 18 个 UKE 输入文件的组合 SHA-256，按唯一锚点复用原分配器、硬件访问接口与 KMDF 提供方，在 `pe-work/vpu-next/candidate/` 生成独立源码。`smmu_routes.inc` 实现路由仲裁和回滚。内部增加预期 SMR、S2CR 与共享许可记录，公开的 v1 接口、请求和授权结构不变。构建只对 ARM64 仲裁器运行语法检查，不链接内核驱动。`evidence.json` 的 `arbiter` 记录输入和生成文件摘要，`model` 记录回归结果。

- 主、附加 SID 都检查完整的有效 SMR 表和软件保留。15 位匹配集合相交的条件为 `((sidA ^ sidB) & ~(maskA | maskB) & 0x7fff) == 0`。主 SID 在 `AllowShare=0`、`AllowReuseExisting=0` 下遇到原有匹配直接拒绝。显示、隔离、FAULT、BYPASS 和多重匹配都不会被接管。超宽 SID、超宽掩码和不支持的表尺寸会被拒绝。
- 共享要求双方同意、原有七项约束通过且硬件匹配唯一。显式采用既有路由要求精确匹配且 S2CR 类型为 TRANS，释放时保留原路由和上下文。同一所有者重复绑定相同附加 SID 返回原索引。附加绑定失败保留已发放的主句柄，调用者仍需释放或注销。候选仅新建 Stage-1 LPAE 路由。允许显式采用既有 S1-OFF 上下文，不新建需要清除不可逆故障状态的 S1-OFF 上下文。
- 申请、附加绑定、释放与 TLB 同步按 `ClientTableLock → SmmuLock` 顺序执行，在锁内核对客户存活并返回授权。注销沿用同一锁顺序。独立的 C 分配器依赖调用者串行化。原接口中的客户编号会复用，调用者必须停止使用已注销的编号。
- 先写 S2CR，再发布 SMR，逐步读回并复核交集。失败时仅反向恢复本次尝试写入且仍能确认的值，回滚无法确认时隔离对应上下文。若 SMR 始终无法撤销，会尝试将仍属于本次申请的路由设为 FAULT。此时表中可能仍有重复匹配，不能继续使用该上下文或认定硬件安全。互斥锁不能排除不参与该锁的固件并发写入。

离线对照使用 `model.c` 的模拟寄存器。原版在掩码 0 到 7 的 8 组场景中均重复匹配 `0x1940`，候选全部零写入拒绝。`smmu_test.inc` 按枚举集合核对低三位的 4096 组主路由和 4096 组附加路由，另测高位、全通配、共享、隔离、丢写、读回错误、并发改写、回滚和释放失败。`smmu_race.inc` 用主机临界区和模拟内核服务运行生成的五个入口，执行 16 轮、每轮 4 组、每组 8 线程的竞争。还使用未改动的 UKE 通用测试核对兼容性。这些结果只覆盖所测的寄存器格式和模拟时序。

## 尚须解决

1. 需要经过 muyu 验证的共享资源仲裁器。UKE 参考源码直接映射 CmdDb、RSC、SMMU、GCC、QMP、IPCC 和 TCSR。不能仅靠硬件 ID 或电源诊断驱动代替仲裁器。实机需证实初始化顺序、四项投票、GDSC、复位和真实上下文布局。
2. 尚无实机交接快照，需确认有效 SMR、S2CR、上下文归属、寄存器格式和外部写入者的同步协议。离线修复不会改写既有重复项，也无法据此判断实机是否存在冲突。未开启 DMA。
3. ARM64 模拟在 ACTLR 通过后捕获两个额外的页映射请求。`0xFFADE000 → 0x17421000` 对应原厂计时器，`0xFFADF000 → 0x00508000` 的目标用途和所有权尚未核实。两者均在常规视频 IOVA 窗口以外。闭源 SYS 还含 PAS 9 的安全调用和固定固件路径。需要验证平台授权、固件独占、引导认证、中断、恢复和异常退出。仅有 `_CRS` 无法解决这些条件。没有替换二进制路径或修改原始包。
4. 需要核对 MF 运行时、两种架构的 COM/MFT 注册和可用的 GPU 共享路径。最终验收应包含已知 H.264 码流解码到 NV12、NV12 编码再独立解码核对帧数与图像、并发和休眠恢复，还需确认确实走目标硬件。当前没有任何真实帧处理结果。

## 从仓库根目录复测

```powershell
pwsh -NoProfile -File tools/build_muyu_vpu.ps1
```

使用仓库现有 `.venv` 的 `pefile`、`pe-work/emu-lib` 的 Unicorn、LLVM、Zig、iASL、EROFS 工具、WDK/SDK 10.0.26100.0 和 Microsoft ARM64 链接器。输入取自 `pe-work/gpu/reference/VPU`、`pe-work/uke-latest`、`pe-work/uke-efi`、原厂 DTS 和 ODM 镜像。源包按 SHA-256 固定。可选 NTFS 对照使用已核实的单个连续区间 `0x1EDB53000` 和整文件 SHA-256，镜像缺失会标记跳过，其他版本会停止。

`machine.py` 只模拟指定版本 SYS 的部分 ARM64 代码。系统调用、映射、延时和资源请求都由内存桩替代，不执行安全调用。`model.c` 把 UKE 分配器和投票模块链接到独立主机模拟程序。`abi.c` 用 WDK 头做编译时接口检查。`probe_test.py` 在虚拟 Windows API 下模拟 ARM64 预检成品，覆盖正常、PE 盘符、固件损坏、仲裁器缺席、隔离、MFT 缺失和输出失败。`pe-work/vpu-next/manual/` 仅包含诊断程序、本说明和证据清单，其他中间文件在上级工作目录。

## 离线核对已有交接快照

`Resources/Drivers/muyu-vpu/handoff.py` 只接受标准输入中的 JSON。输入为 `idr0`、`idr1`、`idr2` 三个 32 位值和 `smr`、`s2cr` 两个按硬件索引排列的完整数组，值可用整数或 `0x` 字符串。仅适用于参考分配器使用的 SMR 有效位在 bit 31 的格式。工具不会采集数据或访问硬件。

```powershell
Get-Content -Raw -LiteralPath pe-work/vpu-next/handoff.json | python -B Resources/Drivers/muyu-vpu/handoff.py
```

退出码 2 表示数据不全或几何参数不兼容，3 表示存在精确或带掩码的 SID 冲突或空槽不足。0 仅表示未发现这些阻碍，不能判定上下文可用或允许部署。工作区没有实机快照，现有验证使用合成输入。
