# muyu 的 SSC 诊断与 Windows ARM64 驱动

当前只完成离线检查。`muyu-ssc.exe` 是 Win32 控制台程序，可独立于 UMDF 使用。`muyu_ssc.dll` 是完整 Windows 的未签名 UMDF 2.33 / SensorsCx 候选驱动。尚无 muyu 实机的 SSC SUID、属性、采样或自动旋转验证结果。

## 本机数据

构建输入固定为 `pe-work/uke-latest` 的 `f9953984fd1254c415e3fbd524ccf7cf45a3f283`。构建校验快照清单和引用源码的 SHA-256，保留该版 FastRPC `<目录>/DIR` 修复。`/mnt/vendor/persist/sensors/registry/registry/DIR` 应打开对应的父目录，普通文件和重解析点不能成为目录。该路径只映射到数据目录内的 `readwrite\registry\registry`。

虚拟 `/sys/devices/soc0/soc_id` 通过 `apps_std_fread` 返回 `642\n`。`MTP` 依据 `Resources/DTBs/muyu.dts` 的 `cliffs-mtp` 和板号 8。子型号 `0`、平台版本 `65536` 和修订号 `1.0` 沿用参考值，未从实机读回。工具不改系统 SoC 标识。

原厂 `vendor_a.img` 的 `sns_reg_config` 指定 `json.lst`，构建按 `odm_a.img` 中这份清单原序复制 64 个 JSON。保留原厂 BMI26x 文件，其 `soc_id` 列表排除 642。下表为 642/MTP 选中的候选配置，原机 persist 目录项也有对应名称。总线实例和 IRQ 是 SSC 侧配置值，不能直接用作 Windows AP 侧 GPIO 或总线资源。

| 候选硬件 | 查询类型 | 原厂配置 |
| --- | --- | --- |
| LSM6DSO | `accel`、`gyro` | 实例 3，`bus_type=1`，`i3c_address=10`，IRQ 137，方向 `-x,-y,+z` |
| STK3BCX | `ambient_light` | 实例 4，`slave_config=72`，IRQ 78 |
| SIP1328 | `ambient_light_back` | 实例 7，`slave_config=91`，IRQ -1 |
| QMC6308 | `mag` | 实例 1，`slave_config=44`，IRQ 133，方向 `-y,+x,+z` |

`sm8635_dynamic_sensors.json` 指定的 `sns_tppe.so` 来自本机 `dsp_a.img` 的 `adsp` 目录。`chre_dynamic_sensors.json` 指定的 `chre_qsh_shim.so` 来自 `vendor_a.img` 的 `/lib/rfsa/adsp`。两者是供 DSP 读取的 Hexagon ELF，已核对注册函数导出。未检验厂商信任链或实际装载。数据只供本机本地诊断，不含原始 persist、个人校准值或完整 ADSP 固件。原厂数据的授权独立于随附的 UKE MIT 许可证。

## PE 和完整 Windows 的分层检查

便携包只含工具、只读数据、清单、说明和参考许可证。保持 `muyu-ssc.exe` 与 `data` 同级。以下命令是后续获准实测时的分步检查，不会在构建时访问设备。

| 阶段 | 命令 | 能证明的内容 |
| --- | --- | --- |
| 离线 | `muyu-ssc.exe --check` | 无需 ADSP。检查目录探测、FastRPC/TFTP 路径、清单顺序和 68 个文件的 SHA-256。可用 `--data DIR` 指定数据根目录。 |
| 被动观察 | `muyu-ssc.exe --observe` | 只读 `\\.\MuyuAdsp` 的一份 `AdspReport`，使用 Bernoulli 的 `observer.h`。`rx_ssc400` 只计当前窗口内的服务公告，零也不能排除服务存在。 |
| 主动传输就绪后 | `muyu-ssc.exe --status` | 以只读权限检查 `GET_STATUS` 和 `QRTR_LOOKUP(400, *)`。成功只说明找到了端点。 |
| 单项发现 | `muyu-ssc.exe --discover --type accel --seconds 20` | 核对远端节点、端口、QMI 事务和客户端，等待匹配的 SUID 与属性。 |
| 单项采样 | `muyu-ssc.exe --sample --type accel --seconds 15` | 等待有效原始样本，运动传感器按 25 Hz 请求，环境光按变化上报。每项最多显示前五条，汇总显示总数。 |
| 可选文件桥接 | `muyu-ssc.exe --sample --type ambient_light --bridge --seconds 45` | 仅当具备下述主动接口且没有其他桥接服务时使用。运行 TFTP、FastRPC 传感器 PD 监听与采样，结束时关闭线程及句柄。 |

当前 `ACPI\MYUA0001` 驱动只支持观察，不能处理主动请求。`--status`、`--discover` 和 `--sample` 默认打开参考 ABI 的 `\\.\UkeAdsp`，支持 `--device \\.\其他兼容名称`。禁止用 `--device` 把当前观察接口当主动接口。工具不启动 PIL，不映射 SMEM，不配置 SMMU，也不安装驱动。

主动接口须实现 `drivers/common/include/uke/adsp_ioctl.h` 的完整缓冲区大小和取消语义。需要正确的 ADSP 交接、资源仲裁、GLINK `IPCRTR`、QRTR 收发与服务查询。工具用本地端口 `0x3142`，UMDF 使用 `0x3100`。可选 `--bridge` 还需可并行打开的句柄、`QRTR_ANNOUNCE_TFTP`、端口 `0x1000` 及传输端口、FastRPC sensors PD 2、有效 SMMU 映射和可取消的 `listener_next2`。桥接使用本机专用、可信且可写的 `data` 目录。不要和已运行的 UMDF 或另一份桥接进程共用服务。后续运行会重用 `readwrite`，便携包排除此目录。

省略 `--type` 会同时检查表中五个类型，全部完成才返回成功。单项缺失时可按类型分别检查。超时默认 15 秒，范围 1 至 120 秒。此限时针对查询和收包循环，退出仍取决于内核完成或取消同步 I/O。Ctrl+C、正常结束或传输错误时尝试向已请求的流和订阅发送 disable，不等待 disable 回执。原始值未经显示方向转换。

| 退出码 | 含义 |
| --- | --- |
| 0 | 当前命令要求的阶段完成。`--observe` 不要求发现 SSC。 |
| 1 / 2 / 3 | 参数错误 / 打开失败 / 接口结构不符 |
| 4 / 5 / 6 | 服务 400 缺失 / I/O 失败 / QMI、SSC 或属性矛盾 |
| 7 / 8 / 9 | 限时内未全部完成 / 观察报告异常或数据目录检查失败 / 用户取消 |

## 完整 Windows 集成边界

`windows\muyu_ssc.inf.in` 仅为模板。`@SSC_HID@` 等待真实专用 SSC 节点，未保留 UKE 的 ROOT 或 ACPI 匹配。`pe-work/uke-efi/Platforms/Xiaomi/ukePkg/Acpi/UkePeripherals.asl` 的 `SNS0` 依赖 `\_SB.ADSP`，`UkeSensorHubRev57.asl` 是旧平台独立枚举方案。当前观察节点不能满足该依赖。未修改主 ACPI、PE 或 WIM。

完整 Windows 需要可用的 UMDF 2.33、WUDFRd、WUDFHost、SensorsCx0102、SensorsUtilsV2 和传感器服务。当前 PE 缺少这些关键组件。驱动固定使用参考的主动设备名，需允许 UMDF 宿主访问。未来集成时将 `data\readonly` 对应到 `%ProgramData%\muyu-ssc\readonly`，宿主需要读取配置和在私有 `readwrite` 下写入注册数据的权限。不要给普通用户授予修改 DSP 模块的权限。

DLL 暂按参考驱动建立加速度、陀螺仪和前后环境光四个逻辑传感器。`mag` 仅在探测工具中实现。Windows 的方向换算沿用参考值，需用平放、四边朝上、绕各轴旋转、分别遮挡两侧光感等实测核对。传感器枚举成功仍需逐项验证 SUID、属性和变化中的样本。DLL 未验证加载、休眠恢复、传感器服务集成或自动旋转，模板未生成安装包。

## 复现

在仓库根运行 `& .\tools\build_muyu_ssc.ps1`。需要本地 `.venv` 的 Python 和 pefile、7-Zip、`tools/erofs`、LLVM、MSVC x64、SDK/WDK 10.0.26100.0、原厂镜像和已解出的 PE `System32`。构建读取 `Resources/Drivers/muyu-adsp/observer.h`。若本机缺 ARM64 静态 CRT，脚本只在 `pe-work/ssc-next/toolchain` 下载和校验固定微软 VSIX，并从中提取两个库，不调用安装程序。

`pe-work/ssc-next/manifest.json` 列出输入参考、产物哈希及直接导入，`sensor-data.json` 列出原厂来源和哈希，`build.log` 记录 x64 协议测试、模拟传输、桥接和取消测试。ARM64 产物仅做静态核验。源码移植脚本位于 `Resources/Drivers/muyu-ssc`，引用的快照保持原样。
