# 设计决策

做出的选择，以及尝试过但未采用的方案。

## 13. 为 PS5 Slim 做出的选择

- **端点布局**从 USB 描述符读取（[第 4 节](bluetooth.md#4-hci-transport-corebluetoothusb_hci_transportcpp-platformps5ugen_devicecpp)）；时序较慢的控制器会得到更长的等待时间；不依赖寻呼，因为 Slim 的控制器寻呼不可靠（设备大多自行拨入）。
- **服务模式**：一个常驻进程，带 Web API 和页面，按设备保存配对信息，自动接受已配对设备；由用户选择设备。
- **AVDTP**：耳机驱动的设置流程（[第 9 节](audio.md#9-a2dp-setup-a2dpsessionstart-a2dpsessiononsignal)）和提前绑定入站通道。
- **流控**阈值（[第 7 节](bluetooth.md#7-eventacl-loop-and-l2cap-btstackpoll)）。
- **算术**：剩余时间使用有符号数（曾因无符号下溢导致程序卡死），RSSI 使用有符号数，SBC 能力列表按长度遍历。

## 16. 设计决策

### 16.1 我们选择了什么，以及为什么

| 决策 | 原因 |
|---|---|
| 端口与适配器：`app -> service -> core`，`platform -> core/ports` | 每一层都能在 PC 上的 gtest/gmock 下运行；所有与主机相关的代码都在 `src/platform/ps5/` 中，`core` 不含主机头文件 |
| C++20，不使用异常和 RTTI（主机端使用 `-fno-exceptions -fno-rtti`）| payload 体积小，不会因主机运行时而产生意外；接口都是纯头文件，因此测试可以使用 RTTI |
| 协议栈自身不休眠也不读取时钟：时间来自 `IClock`，且只在 `poll()` 内部传递 | 测试可以推进假时钟，使 20 秒的超时在几毫秒内跑完；代码仍使用与主机上相同的等待逻辑 |
| 单一射频线程；Web 线程只提交一个待处理命令并在互斥锁下读取快照 | HCI 侧不会被两个线程同时触碰；第二条命令会得到 `Busy`，而不是产生竞态 |
| 启动时射频关闭，由用户从页面开启 | 未经要求不会打开任何 USB 设备：内置芯片与手柄共用（[第 12 节](shared-chip.md#12-the-controller-is-shared-with-the-console)） |
| 推荐使用 USB 适配器 | 芯片完全归我们所有：没有手柄问题，从选择音响到出声只需 11 秒，而内置芯片约需 105 秒（[12b](shared-chip.md#12b-starting-the-radio)） |
| 从 USB 描述符读取端点布局（`libSceUsbd`），而不是靠行为猜测 | 行为检测会在错误的管道上挂载读取，破坏了手柄的重连（[12c](shared-chip.md#12c-what-the-usb-descriptors-say-libsceusbd-toolsusbprobe)） |
| 接受主动拨入的已配对设备；拒绝并记录未配对设备（`foreign_requests`）| 主机不会让随便路过的人配对；自行重连的音响可以直接工作 |
| 配对信息按适配器和设备存为文件，名称按设备保存 | 同一台音响可以同时与内置芯片和适配器配对；普通文件便于检查和测试 |
| AVDTP：先等待设备启动流程（连接由我们发起时等 1 秒，由设备发起时等 20 秒），然后由我们接管 | 耳机各不相同：如果主机什么都不做，Sony WH-CH720N 约 8 秒后挂断，WH-1000XM5 两到三秒后挂断（这里原为 3 秒，2026-10-25），Creative 音响则较晚才打开通道；立即启动会与主动发起流程的设备冲突（链路超时，2026-10-18） |
| 流控：最多 5 个未确认数据包，31 ms 后仍无完成报告则计为完成 | 3 个数据包和 100 ms 的限制会把串流压到约 40 包/秒并导致丢音（`bt_stack.cpp`） |
| 串流：每个数据包在 MTU 允许范围内尽量多放 SBC 帧（最多 8 帧），队列裁剪到 50 ms，发送按时钟节奏进行 | 低延迟且无突发；采集不到数据时用静音填补空缺 |
| 仅使用 SBC，优先 joint stereo，bitpool 40（「普通」）或 53（「高音质」，在页面上选择），均限制在设备支持的范围内；优先 48 kHz，线性重采样到 44.1 kHz | 所有音频设备都支持 SBC；参数简单，且在长时间测试中已经够用（[12d](shared-chip.md#12d-soak-test-on-the-consoles-chip-2026-10-24)） |
| libsbc 是未经修改的子模块；`src/compat/config.h` 提供其构建设置 | 上游代码保持原样；此处不测试它 |
| 自建小型 HTTP/1.0 服务器，配一个 JSON 写入器；每个连接一个线程，最多 8 个，满时返回 `503` | API 只有少量路由；连接槽位在套接字关闭之前归还，因此客户端永远不会遇到「服务器已满」 |
| 单一控制页面，嵌入 ELF（`tools/embed.py`）| 无需部署其他内容 |
| 通知直接从调用线程发送（`sceKernelSendNotificationRequest`）| 每次会话只有几条（启动、「Streaming to ...」、失败）；不值得为此引入队列和带 400 ms 延迟的工作线程。如果发现主机会丢弃发送过近的消息，可以恢复队列（见 git 历史） |
| 日志：供页面使用的 300 行环形缓冲区，以及每秒刷新一次的文件，达到 512 KB 时轮转；不写入内核日志；时间戳使用 UTC | 页面无需读文件即可显示日志；文件能在崩溃后保留且不会无限增长；主机的内核日志保持可读 |
| 同一时间只运行一个副本（在 `/data/sono/sono.lock` 上使用 `flock`）；新副本通过进程名查找旧副本（`thr_set_name`/`sysctl(KERN_PROC_PROC)`）并要求其退出（`SIGTERM`）| 再次发送 ELF 会替换正在运行的程序；按进程名查找在其 Web 服务器启动之前就能生效，不像 HTTP 探测 |
| Web 服务器使用固定端口（8686），而不是带备用的端口范围 | 主屏幕条目始终指向 8686；备用端口会让它悄悄失配。`start()` 已经每 2 秒重试一次，这也覆盖了端口被其他程序短暂占用的情况 |
| 主屏幕条目通过系统安装器注册，并使用标记文件（[第 15 节](program.md#15-home-screen-entry)）| 只在此前未被接受时才重试 |
| 两阶段构建，把 stage 1 嵌进 stage 2，运行时存为 `/data/sono/sono.elf`（[第 16 节](program.md#16-自启动副本休眠恢复)）| 主屏幕图标在 payload 未运行时能靠浏览器 AppCache 打开缓存页面，再让 elfldr 启动这份副本；单次发送 ELF 即可完成安装和更新 |
| HCI 控制传输遇到 `ENOTTY`/`EBADF`/`ENODEV`/`EIO` 就标记传输失效，唤醒时主动重开适配器（[第 16 节](program.md#16-自启动副本休眠恢复)）| 休眠会重新枚举 USB；在失效的 ugen 描述符上持续寻呼只会刷日志，重开才能恢复自动回连 |
| PC 端用 CMake 构建（普通、线程和地址 sanitizer），主机端用 Makefile 构建 | 两种构建使用不同的编译器和标志；测试位于 PC 端构建中 |
| 除 `third_party` 外全部使用 `clang-format`（Microsoft 风格，指针靠左，始终使用花括号）| 统一风格，减少评审噪音 |

### 16.2 尝试过或考虑过但未采用的方案

| 想法 | 未采用的原因 |
|---|---|
| 从系统读取手柄状态（`scePadOpen`、libSceMbus），只在没有手柄使用蓝牙时才开启射频 | 我们的进程调用 `scePadOpen` 被拒绝（`0x809b0081`），Mbus 没有给出有用的应答；要绕过它需要修改进程凭据，风险过高（12，[12a](shared-chip.md#12a-telling-whether-a-gamepad-uses-the-bluetooth-chip)） |
| 嗅探 USB 端点以获知手柄状态 | 读取正是破坏主机协议栈的原因（12） |
| 调查主机内核结构，找出谁占用 `/dev/bt` 和 `/dev/bluetooth_hid` | 该调查导致主机崩溃；不再探测内核内存 |
| 卸载主机的内核驱动或接管芯片 | 会破坏手柄功能；已排除 |
| 用运行时开关调整挂载的读取数量 | 用于测量，之后已移除（12） |
| 在主机芯片上通过行为检测端点角色 | 已改为读取描述符（[12c](shared-chip.md#12c-what-the-usb-descriptors-say-libsceusbd-toolsusbprobe)） |
| 用 `libusb` 处理 HCI 流量 | 可行，但相比 ugen 没有优势，且带超时的同步读取会拆散事件（[12c](shared-chip.md#12c-what-the-usb-descriptors-say-libsceusbd-toolsusbprobe)） |
| 把主机芯片的接口 3 当作第二个控制器 | 它拒绝 HCI 命令（[12c](shared-chip.md#12c-what-the-usb-descriptors-say-libsceusbd-toolsusbprobe)） |
| 我们立即启动 AVDTP，省去音响等待的 9 秒 | 当音响主动发起流程时会产生干扰；见上表中的 AVDTP 行 |
| 关闭主机扫描的更长寻呼轮次，且不设监听窗口 | 已应用于主机芯片（2026-11-02）：主机的寻呼扫描几乎不给寻呼留下射频时间，因此整个寻呼期间都将其关闭。20 秒监听窗口已取消；无人应答的寻呼会要求再次 Connect。外部适配器不变。另一实现在 MediaTek 芯片上测得采用此方案后每次寻呼约 1 秒（#6/#34）；此处尚未测量 |
| 通过免提 profile 读取耳机电量（RFCOMM 上的 AT 命令，以及 SDP 中的音频网关记录）| 曾作为探针在主机上尝试（2026-10-30），随后放弃。三款耳机中只有 Redmi Buds 打开了免提通道，而且只在它自行连接到我们时；它通过 `AT+IPHONEACCEV` 以 10 为步长上报电量。WH-CH720N 和 Creative 音响从未检索该记录。要从每款耳机获取电量，需要我们自己打开通道（SDP 客户端和 RFCOMM 发起方），且无法保证它们会应答 |
| 在页面之外再做一个启动器菜单（ps5-payload-websrv 启动器的扩展）| 它只能绘制自己的列表（`showCarousel`），无法显示 HTML，因此功能不如页面；而且其沙箱框架需要 `Access-Control-Allow-Origin: *`。已移除：页面可从主屏幕条目和任意浏览器打开，程序由 payload 管理器启动 |
| 启动内置射频前弹出确认窗口 | 已改为仅在页面上显示警告文字 |
| 根据函数名计算 NID（SDK `nid_encode`）| 其实现不在 SDK 库中；8 个 NID 仍以字符串形式保留，每个都紧邻其名称 |
| 在 PC 上测试 `src/platform/ps5/` | 它无法在 PC 上运行；由主机构建编译，并在主机上使用外部适配器验证 |
| 将 `tools/usbprobe`（C 语言）转换为 C++ | 它是一个独立的诊断 payload；不值得 |
