# muyu PCIe RC0 只读配置库

`Rc0.c` 与上级目录的 `muyu_rc0.c`、`muyu_pcie.c` 一起链接，复用 `MuyuPlanConfigRead` 和 `MuyuCheckEndpoint`。本目录没有 EFI 入口、协议注册、裸 MMIO、配置写入或电源控制。库不会自动探测或启用硬件。

## 复现

在仓库根目录运行。需要 Python 3、LLVM 的 `clang` 和 `lld-link`，以及已初始化的 `Mu_Basecore/MdePkg`。工具在 `PATH` 中时可直接使用第一条命令。第二条命令还会运行 ARM64 模拟测试，需要当前 Python 能导入 `unicorn` 和 `pefile`。

```powershell
python -B Resources/Drivers/muyu-radio/uefi/verify.py
python -B Resources/Drivers/muyu-radio/uefi/verify.py --emulate-arm64
```

可用 `--llvm-bin` 指定 LLVM 工具目录，用 `--edk2` 指定含 `MdePkg` 的源码根目录。默认以真实 EDK2 头文件和编译器内建函数实现构建 x64、ARM64 两种 COFF 测试程序，并在本机执行对应架构的测试。脚本会明确报告跳过的 ARM64 执行。临时文件位于本目录，退出时清理。无需固件备份、启动日志、WDK 或已连接设备。

`test_rc0.c` 使用合成数据。测试覆盖两种读取后端、分段 GCD 描述、配置窗口每一页的归属异常、每个偏移和宽度、两端身份、能力链、逐次读取失败以及最后一次快照变化。失败时报告断言行号。ARM64 模拟器只映射测试映像和栈。

## 调用约束

- `Rc0CheckRanges` 只查询 GCD 描述符，逐段核对七个范围的完整覆盖、类型、所有者、UC 属性和读保护。失败位置为该段 `Address + Checked`。资源映射不能证明供电和链路状态。
- `Rc0Identify` 在同一事务中读取桥和端点的必要字段，核验 `00:00.0`、`01:00.0`、`17CB:1107`、链路及 MSI 能力。只有 `EFI_SUCCESS` 时才可使用输出。
- `Rc0ReadConfig` 使用 `EFI_PCI_ADDRESS` 编码。仅允许段 0、上述两个 BDF、常规配置区前 256 字节、自然对齐的 8/16/32 位元素。每次读取一个对齐 DWORD，全部成功并通过最终快照检查才复制到缓冲区。全一值按失败处理。读取任意偏移不能代替完整身份核验。

调用方须在整个事务期间持有配置锁，确保资源、供电、权限和回调有效。`Power` 仅检查已验证的原厂配置标记。`Sample` 必须取得新鲜状态并返回非零代次，状态失效时更新代次。`Load` 和 `Root` 只能提供一个。前者接收规划后的地址，须由受保护的读取后端处理访问异常。后者要求事先独立核验根桥提供者、父句柄、拓扑及错误返回语义。不能从未核实的桥自行填充信任字段。当前合成测试无法证明实机满足这些前提。
