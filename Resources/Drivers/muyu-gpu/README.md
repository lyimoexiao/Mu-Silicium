# muyu Adreno 735 与双路 DSI

THP19 将 `MYUG0735` 的 D3D11 渲染和 `MYUD0001` 的内屏输出分开测试。RAM PE 启动时保留 BasicDisplay，只检查固件交接条件。

## 手动验证

在刚启动的诊断 PE 中运行 `muyu-panel both`。它会依次检查固件交接、在 BasicDisplay 下验证 Adreno、加载 MuyuPanel，再通过新显示驱动重复渲染。若只有一项需要测试，可在新会话中使用以下命令。

| 命令 | 操作 |
| --- | --- |
| `muyu-panel check` | 查询固件表、设备和显示模式，保留当前驱动 |
| `muyu-gpu-test run` | 只加载渲染驱动，验证清屏、三角形和三秒桌面预览 |
| `muyu-panel run` | 单独加载显示驱动，保留已运行的渲染驱动 |
| `muyu-panel restore` | 请求恢复 BasicDisplay |

仅当左蓝、右绿、中缝黑白线和四个白角均可见时，在 25 秒内确认。选择否或超时会尝试恢复 BasicDisplay。若黑屏后无法恢复，重启 RAM PE。查看诊断盘的 `muyu-boot.log`、`muyu-panel.log`、`muyu-gpu.log` 和生成的 `muyu-gpu.bmp`。第二次绘制结果写入 `muyu-panel.log`。

## 验证范围

EFI 检查 GOP、两侧的 DPU 通道、时钟和接口状态，满足条件才发布 `MYDP`。两路共用 `0xE3940000` 的 3200 × 2136 帧缓冲，每行 12800 字节，右半从第 1600 列开始。显示驱动保留固件已建立的扫描状态，通过 CPU 复制更新区域。目前未实现重新初始化 DSI PHY、硬件翻页或独立刷新率切换。

`check.c` 对透明背景、清屏颜色和 alpha 做精确比较。三角形内部的每个 RGB 通道允许最大误差 2，各通道均方误差不得超过 1。离屏读回和桌面采样都无法确认物理面板两侧的输出，仍需目视检查。
