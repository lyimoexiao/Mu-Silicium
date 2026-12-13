# muyu O81 手写笔解码与触摸帧分流

`panel.c`、`muyu_pen.c`、`router.c` 组成 C11 静态库。`muyu_pen_router.h` 提供与系统无关的分流接口，`muyu_pen_touch.h` 提供可插在现有 THP 读取回调内的适配函数。`test_*` 只用于主机测试。没有接入已发布的触摸驱动，没有 SPI 写入、模式切换、BLE 连接或 HID 设备访问代码。**保持笔模式关闭。**

## 读取回调接入

只在 `drivers/muyu-touch/src/nt36xxx/ntinternal.c` 的 `Ft5xGetObjectStatusFromControllerF12` 中使用。保留 `ControllerLock`、原有 `MuyuHasPenPacket` 判断及后续成功和失败分支。不要挂到同名读取的固件启动探测循环。下面是接入示例，测试仅在临时副本中插入调用。

在原控制器头文件之后包含 `muyu_pen_touch.h`。观察模式只处理 `0x1D`，无需时钟、笔型号或笔状态。将这一行放在 `status = MuyuReadFrame(controller, SpbContext);` 后面，早于原有 `MuyuHasPenPacket` 和 `MuyuDecodeValid`。`routed` 是本次调用的局部 `MuyuPenRead`。

```c
MuyuPenRead routed;
status = MuyuReadFrame(controller, SpbContext);
status = MuyuPenObserveRead(controller, status, &routed);
```

严格模式在同一位置用下面一行替换 `MuyuPenObserveRead`，两者只调用一个。传 `NULL` 仍然只分流和验包，不产生笔报告。

```c
status = MuyuPenFilterRead(controller, status, NULL, 0, &routed);
```

| 输入 | 无 hook 的当前主树 | `MuyuPenObserveRead` | `MuyuPenFilterRead` |
| --- | --- | --- | --- |
| 页选择、总线、短读、原帧头检查失败 | 保留原错误路径 | 不读取旧缓存 | 不读取旧缓存 |
| 正常 `0x03` | 原手指解码 | `BYPASS`，原手指解码 | 外层长度、反码、校验通过后交回原手指解码 |
| 可辨认的 `0x1D`，含坏长度、坏校验 | `STATUS_NO_DATA_DETECTED` | 同左，另给验包结果 | 同左，笔处理错误也不能落回手指路径 |
| `0x11`、未知类型 | 沿用原帧头判断 | `BYPASS`，不改变主树行为 | `OTHER`，跳过手指上报 |
| 原帧头通过但 `0x03` 长度或和错误 | 仍可进入手指解码 | 同左 | `STATUS_DEVICE_PROTOCOL_ERROR` |

观察模式不替主树验证非笔数据，适用于核对保留原有触摸行为的接法。若子类型本身损坏，原有帧头判断无法排除误触。严格模式会拒绝现有部分合成测试中只有签名和反码、长度为零的手指数据，也会过滤尚未识别的子类型。在取得本机正常手指和笔的连续原始帧之前，不应把严格策略直接部署到设备。未套用 uke 的扫描模式、行列字段或单一长度限制。

适配函数只决定本次读取状态，不改触摸矩阵、触点 ID、校准字段、计数器或锁。让原回调继续执行，不能直接返回适配函数的状态。主树将 `STATUS_NO_DATA_DETECTED` 计入 `InvalidFrames`，不计入 `BadFrames`。前两次保留触点，连续第三次清理槽和校准目标，若 HID 缓存仍有触点则提交原位置的抬指。队列阻塞后由原缓存回滚并重试。下一帧正常手指清零 `InvalidFrames`。连续三帧缺手指后原轮询间隔会变成 80 ms，这会限制将来连续笔输入的采样率。当前没有重组 `0x1D` 内的 1200 字节手指分片。

## 5435 与 5433 的偏移

偏移从零开始。W 是 SPI 接收区，F 是 `controller->EventBuffer`。`Resources/PE/muyu-spi/muyuspi.c` 定义 `TOUCH_READ_BYTES = 5435`，`gpio_exchange` 在 `spi->buffer + 258` 检查头。`MuyuReadFrame` 以 `MUYU_FRAME_BYTES = 5433`、`hack = TRUE` 调用 `SpbReadDataSynchronously`。`drivers/muyu-touch/src/spb.c` 把长度加 2，完整读取后从 `buffer + 2` 复制 5433 字节。**F 已去前缀，不能再加 2。**

| 字段 | W，5435 字节 | F，5433 字节 |
| --- | --- | --- |
| 被去掉的两个字节 | 0–1 | 无 |
| F 起点 | 2 | 0 |
| H 签名 `A5 61` | 258–259 | 256–257 |
| 小端校验值、反码 | 262、270 | 260、268 |
| 小端 32 位长度字、反码 | 266、274 | 264、272 |
| 校验体起点 `H+20` | 278 | 276 |
| 子类型 `H+56` | 314 | 312 |
| 笔包 P 或手指矩阵 `H+64` | 322 | 320 |
| 笔悬停 `P+16` | 338 | 336 |
| 笔尖 X、Y 和笔环 X、Y | 358、1318、2278、3238 | 356、1316、2276、3236 |
| `0x4BF` 校验体末字节 | 5137 | 5135 |
| `0x509` 校验体末字节 | 5433 | 5431 |
| 额外末字节 | 5434 | 5432 |

原厂 `nt36532_touch.ko` 的 `nvt_ts_work_func` 在 `.text+0x88B0` 至 `0x8914` 使用 Linux 接收区 `+0x101` 和 `0x1438` 字节记录。Linux 的缓冲约定不能直接套到 Windows。原厂 `libtouchreport.so` 在 `0xD9D28` 校验，从 `0xD9E88` 处理 `0x1D`。从 `H+20` 起，将 `LE32(H+8) × 4` 字节按小端 16 位累加，再加 `LE16(H+4)`，低 16 位应为零。两种长度分别覆盖 4860 和 5156 字节的校验体。仅笔帧在 `H+3940` 存在可识别的反码及 1–980 计数时加验内和，此项参考 uke。前缀的电气含义、额外末字节的用途和两种长度在实机上的分布尚未确认。

`MuyuPenRouteFrame` 需要显式指定 `MUYU_SOURCE_WIRE` 或 `MUYU_SOURCE_EVENT`，严格要求各自的完整长度。不扫描签名，不尝试从截断的 W 猜测 F。`MUYU_PEN_SPI_BYTES` 兼容旧接口，仍等于 5433，新代码使用 `MUYU_PEN_WIRE_BYTES` 和 `MUYU_PEN_EVENT_BYTES`。`MuyuPenCheckFrame` 只检查已对齐的 5432 或 5433 字节输入的结构和校验。校验成功不代表子类型已知。

- 只有 `route == MUYU_ROUTE_TOUCH` 会返回 `touch`，它借用输入中 F 的地址，不能跨下一次读取使用。`BYPASS` 仅表示把非笔帧的决定权留给主树。
- `route == MUYU_ROUTE_PEN` 表示识别出笔子类型。即使 `result` 是错误或 `MUYU_PEN_NONE`，也不能用该帧执行手指解码。只有 `result == MUYU_PEN_OK` 时 `report` 才包含新的独立笔报告。
- 离线模拟可将已初始化的 `MuyuPenState *` 和单调微秒时间传给严格模式。每个控制器独立保存状态。序列化压力、帧、轮询和断开，锁内只解析和复制结果，锁外再处理报告。现有旧笔集合与新报告不兼容。未获取实笔轨迹、模式 ACK 和真实压力事件前不要接入上报。

## 主机回归

从仓库根目录运行。第二条额外使用本地 `pe-work/pen-next/emulate.py`、原厂库和 Unicorn。

```powershell
.\.venv\Scripts\python.exe -B Resources/Drivers/muyu-pen/test_router.py
.\.venv\Scripts\python.exe -B Resources/Drivers/muyu-pen/test_router.py --stock
```

测试在本目录创建一次性 `.router-*` 子目录，退出后自动清理。独立构建 x64 和 ARM64 库，并用实际 WDK、KMDF 1.33 和触摸控制器头编译 ARM64 `/kernel` 接口。主机测试直接提取当前 `SpbReadDataSynchronously`、`MuyuReadFrame`、校准、`Ft5xGetObjectStatusFromControllerF12`、轮询、HID 缓存和上报代码。保留一份原回调，另两份只在读后插入各自的适配调用。模拟总线、时钟、锁、注册表和 HID 发送队列，全程使用合成字节。

测试包含 10872 个错误长度、所有 5435 种短读、超长完成、旧缓存、278 个前缀与帧头字节的逐一变异、两种长度共 10016 处校验体逐字节破坏、2400 个触摸位置、三种路径的 300 步十指混合序列和压力超时。强峰反例先验证直接调用 `MuyuDecodeValid` 会产生假手指，再确认无 hook、观察及严格三条回调和受保护的 `MuyuDecode` 都不产生假手指。

`--stock` 将同一组向量交给原厂 ARM64 库片段，核对笔包、四块笔矩阵和校验边界。手指路径在 `0xD9F30` 至 `0xD9FAC` 将 `W[322..5121]` 的 4800 字节逐字节复制到手指矩阵。测试给模拟记录 `+0x98` 提供尾部缓冲，按原厂 `0xD9B38` 设置模拟标志 `0x1898EC`，并核对偏移字段为零时附带的 11 字节复制。以上均为主机结果，未覆盖实机 SPI 波形、Windows 内核调度或笔硬件。

## 输入与时序

每支笔使用一个 `MuyuPenState`，按同一个单调微秒时钟串行调用。时间戳从正数开始，不能回退，同一来源的两次有效输入时间必须递增。使用实际确认过的面板和笔型号。`MuyuPenModel` 采用参考笔的 PID，调用方负责验证 VID、身份、报告图和面板模式，不能仅靠 PID 识别笔。

1. `MuyuPenInit` 选择 `MUYU_PEN_TIANMA` 或 `MUYU_PEN_CSOT` 和 `MUYU_PEN_M80P` 或 `MUYU_PEN_P81C`。切换型号前先断开旧状态。
2. `MuyuPenDecode` 只读解析。传入已对齐的 F 缓冲，长度为 5432 或 5433。后者只读取前 5432 字节。返回 `MUYU_PEN_OK` 才能使用样本，`present=0` 表示该笔帧未通过在场门限。坐标和倾角均保留竖屏方向。`marker` 仅供诊断。
3. `MuyuPenBle` 接收带 ID 的 15 字节 HID 输入。对独立传输 ID 的 GATT 数据先按已验证的报告图组装。只有报告 5 的两个低地址字节提供笔压。接收后调用 `MuyuPenPoll` 处理降为零的压力。`MuyuPenBle` 的 `OK` 只表示已接收。
4. `MuyuPenFrame` 自行解析、融合并输出横屏 HID。`barrel` 只能由已验证的独立按键路径提供，未知时传 0。未收到可信压力时，仅报告悬停。普通手指帧、错帧和未知子类型不刷新手写笔超时。手指解码应由上游按确定的子类型单独分流。
5. 由调用方周期性运行 `MuyuPenPoll`，包括无中断、错帧和只有触摸输入的时段。建议约 5 ms 一次。超过 40 ms 未取得新压力样本时抬笔，超过 50 ms 未取得有效笔帧时离开感应范围。新笔画只用 8 ms 以内的预到压力。这些是保守的软件策略。若未轮询而首个恢复帧跨越超时，该帧优先用于释放旧状态。
6. 笔断开、休眠、固件重载或模式切换前调用 `MuyuPenDisconnect` 并提交可能的离开报告。之后重新初始化。`MuyuPenFrame`、`MuyuPenPoll` 和 `MuyuPenDisconnect` 只有返回 `MUYU_PEN_OK` 时才有新报告。`NONE` 和负值都不能重用输出缓冲。负值见头文件。

## 报告约定

`MuyuPenHidDescriptor` 为独立的 119 字节 Pen 集合。`MuyuPenReport` 是 12 字节小端报告。原触摸驱动已有相同 ID 的旧笔集合，不能直接追加本描述符，也不能将新报告送入旧 `HID_PEN_REPORT`。

| 偏移 | 含义 |
| --- | --- |
| 0 | ID `0x0B` |
| 1 | bit 0 笔尖，bit 1 侧键，bit 5 感应范围，其他位为常量零 |
| 2、4 | X、Y，逻辑范围 0–31999 和 0–21359，物理尺寸按当前 EDID 的 239 × 163 mm |
| 6 | 压力 0–16383，M80p 的 0–8191 按比例四舍五入，P81c 直通 |
| 8、10 | 有符号 X、Y 倾角，单位 0.01°，范围 ±6000，缺少有效笔环时为零 |

目前采用横屏 `X = portraitY`、`Y = 21359 - portraitX`，倾角同向旋转。尚缺 muyu 实笔轨迹验证方向，无手指半屏交换、uke 边缘标定、按键推断或手掌抑制。

## 构建与回放

构建依赖现有 LLVM、VS C++、SDK 10.0.26100 和 `.wdk/c` 内的 ARM64 库。`--compare` 额外编译现有 uke 快照的主机测试和对照库。下列完整重建命令会覆盖 `pe-work/pen-next` 内的旧产物。单独构建可通过 `build.py --output <目录>` 指定其他位置，原回放和证据脚本仍使用默认目录。只跑分流回归请使用前面的 `test_router.py`。两个 `decoder.dll` 都只供测试，ARM64 版本没有入口点，供模拟器加载。

```powershell
.\.venv\Scripts\python.exe -B Resources/Drivers/muyu-pen/build.py --compare
.\.venv\Scripts\python.exe -B pe-work/pen-next/stock.py
.\.venv\Scripts\python.exe -B pe-work/pen-next/check.py
.\.venv\Scripts\python.exe -B Resources/Drivers/muyu-pen/replay.py tm m80p pe-work/pen-next/synthetic.jsonl
```

`stock.py` 和 `check.py` 需要本地备份、EROFS 工具、`pe-work/radio/stock_radio.py`、`pe-work/emu-lib`、`pefile` 和固定的 uke 快照。仅回放自有数据时运行无 `--compare` 的构建和最后一条命令即可。输入每行一个 JSON 对象，含 `us` 和 `type`。`frame`、`ble` 通过 `hex` 提供完整报文，`frame` 可选 `barrel`。`poll` 和 `disconnect` 无载荷。回放程序仅打印解析的 JSON，不读取设备。`synthetic.jsonl` 全部是合成数据。

详见本地 `pe-work/pen-next/REPORT.md`。算法参考 uke `f995398` 的 `uke_pen_hand.c`、`uke_pen_proto.c` 和 `uke_touch_proto.c`。两套坐标表取自 muyu 的 O81 ODM 配置。参考代码的 MIT 许可如下。

> MIT License
>
> Copyright (c) 2026 uke-woa-repository contributors
>
> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.
