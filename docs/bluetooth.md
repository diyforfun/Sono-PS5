# 蓝牙协议栈

USB 传输、控制器初始化、连接、L2CAP 和 SDP。

## 4. HCI 传输（`core/bluetooth/usb_hci_transport.cpp`、`platform/ps5/ugen_device.cpp`）

控制器是 `/dev/ugen0.2`。通过 FreeBSD 的 `USB_FS_*` ioctl 建立 65 个传输（transfer）：

| 传输 | 作用 | 大小 |
|---|---|---|
| 0-47 | HCI 事件（异步读取） | `0x104` |
| 48-63 | ACL 入站（异步读取） | `0x44c` |
| 64 | ACL 出站 | `0x44c` |

**不同硬件版本的端点编号不同**：

| | 事件 | ACL 入站 | ACL 出站 |
|---|---|---|---|
| fat PS5 | `0x82` | `0x81` | `0x01` |
| PS5 Slim | `0x81` | `0x82` | `0x02` |

布局在射频启动时从设备描述符读取（`Ps5UsbDirectory::discoverLayout`，libSceUsbd，只读；第一个 `e0/01/01` 接口，带一个中断入端点、一个批量入端点和一个批量出端点，批量出端点使用与批量入端点相同的编号），主机芯片和适配器都一样。其余一切——打开、命令、事件和 ACL——都通过 ugen 进行。如果无法读取描述符，适配器使用标准布局，主机芯片则使用下面的行为检测。

`UsbHciTransport::detectRoles`（备用方案）在启动时运行一次（由 `BtStack::start` 调用）：它按 fat 布局打开，每 1.5 秒发送一次 `Read Buffer Size`（`0x1005`），观察 Command Complete 从哪个 IN 管道返回。如果从第二个管道返回，说明是 Slim 布局：关闭设备，用 `select()` 选择标准布局（`0x81`、`0x82`、`0x02`），然后重新打开。结果在整个进程生命周期内保留，不会在每次连接时重新检测。

- HCI **命令**在 `UsbHciTransport::command` 中以控制传输方式发出（`USB_FS_SETUP`、`bmRequestType=0x20`）。
- `UsbHciTransport::pump(timeout)` 重启空闲读取，`reap()` 回收已完成的传输。一次传输中连续的数据包会被拆到两个队列中（`core/bluetooth/` 中的 `HciPacketQueue`，事件和 ACL 各 32 个槽位）；队列满时丢弃最旧的数据包。队列以及角色检测所等待的 Command Complete 判断都不涉及内核调用（`tests/unit/hci_packet_queue_test.cpp`）。
- **`UsbHciTransport` 与 `UgenDevice` 的划分。** 传输层的所有决策都在 `core` 中，并可在 PC 上运行：打开多少个读取（48 个事件、16 个 ACL；无法打开的传输会结束循环，只要事件和 ACL 各有一个，较少的读取也够用）、何时启动空闲读取（在每次 `pump` 开头，因此完成的读取会在下一次 `pump` 时重新启动，而不是立即重启）、错误或空读取如何处理（计数，但不入队）、等待唯一输出传输的 1 秒、关闭顺序（先停止所有正在运行的传输，再拆除传输表）。只有内核调用放在 `UgenDevice` 中，位于 `IUsbDevice`（`core/ports/usb_device.hpp`）之后：包含 65 个传输、每个带 0x44c 字节缓冲区的表、`USB_FS_START/STOP/COMPLETE`、控制请求以及等待（`usleep`）。测试用 `FakeUsbDevice`（`tests/support/`）扮演内核，手动完成传输，并在传输层等待时推进时钟（`tests/protocol/usb_hci_transport_test.cpp`）。
- `UsbHciTransport::sendAcl` 使用单个输出传输，并最多等待 1 秒让上一个传输完成。
- 系统自身的流量也经过同一个控制器，因此对其他实体命令的应答只计数并记录前 50 条，不做处理。
- 诊断：按端点统计的计数器（`UsbHciTransport::describe`），在传输层关闭时记录到日志。

## 5. 控制器初始化（`BtStack::start`）

1. `IHciTransport::open`；失败表示「射频忙碌」。
2. 角色检测与重新打开（[第 4 节](#4-hci-transport-corebluetoothusb_hci_transportcpp-platformps5ugen_devicecpp)）。
3. 外部适配器执行 HCI Reset；主机自带芯片从不重置。
4. 适配器固件（[5a 节](adapter-firmware.md#5a-adapter-firmware-corebluetoothfirmware-realtek_firmware)）：`Read Local Version`，若 Realtek USB 芯片仍处于 ROM 模式则上传补丁，然后再次重置。
5. `Read Buffer Size` 给出 ACL 大小和信用数（无应答时默认 7 x 1021；Slim 报告 8 x 1021）。
6. `Set Event Mask`、开启 Secure Simple Pairing、`Write Inquiry Mode`（`0x0c45`，值 2：带 RSSI 和 EIR 的结果，EIR 携带设备名称），另外还有几条只读命令，其应答会记录用于诊断。适配器还会设置 Class of Device `04 01 00` 和本地名称 `Sono`；主机芯片则保留自身设置。
7. `drop_stale_links`：在适配器上关闭扫描，然后对句柄 1-8 执行 `Disconnect`，清除被强杀的 payload 遗留的链路。在主机芯片上只断开我们自己的链路，因为这些句柄可能属于手柄。
8. 开启寻呼扫描（page scan），使已配对的设备可以连接到我们。主机芯片会恢复其协议栈原有的设置（`restoreScan`），若原来关闭则开启寻呼扫描。

## 6. 连接与配对（`core/bluetooth/bt_stack_link.cpp`、`bt_stack_inquiry.cpp`）

**查询（inquiry）**（`BtStack::scan`、`runInquiry`）：GIAC，最多 30 秒。`onInquiryRecord` 只保留音频/视频类设备，并在存在 EIR 数据时从中取名称。`is_junk` 标记电视和回音壁（按次要设备类和名称列表）；这只是 UI 中的「其他设备」提示，绝不影响选择。

在主机芯片上，主机协议栈在工作时会写入自己的事件掩码，从而关闭查询结果，因此在该芯片上 `runInquiry` 每次查询前都会重新发送我们的掩码（适配器则保留启动时设置的掩码），并且在 3 秒无结果时再发一次。会等待 Inquiry 的 Command Status；若返回「command not allowed now」「rejected, limited resources」或「busy」（0x0c、0x0d、0x3a，表示主机正在查询或寻呼），则一秒后重试，最多六次；任何其他状态都会结束扫描。如果扫描结束时没有收到任何结果事件，会在日志中说明，从而可以区分空列表和掩码被改掉的控制器。

如果设备应答的 EIR 数据中没有名称（Sony 耳机就是如此），扫描后会通过 Remote Name Request 获取名称（`fetchNames`）：对信号最强的四个未命名设备逐一请求，每个 2 秒，无应答则取消。否则列表中只有其地址。

**出站连接**（`BtStack::connectTo`）：选择设备的配对信息（`setBond`），然后执行 `page_device`：最多 3 轮 Create Connection，每轮 12 秒。各轮之间交替使用不同的包类型和角色切换（全部类型 / 仅 DM1）。延迟到达的「ACL already exists」（`0x0b`）会先被视作我们自己的链路并给予完成时间，然后才做清理。接着执行 `encryptLink`。刚完成配对的耳机不会加密该链路，也不会在其上应答任何 AVDTP（Discover 和 configure 一直无应答直到超时）；下一条链路则两者都会做。因此在主机芯片上，密钥一保存就断开链路，短暂停顿后再用密钥拨号一次（`connect: paired, dialling again for the audio link`）；适配器不这么做。停顿是因为耳机在链路断开后仍短暂保留其 A2DP 状态，在清除之前会拒绝传输通道。如果第二条链路失败，会话结束，页面会要求再次 Connect；密钥会保留，因此下一次尝试就是普通的已配对连接。

**在主机芯片上**，协议栈自身的寻呼扫描几乎占满射频时间，几乎不给寻呼留下机会，因此整个寻呼过程（上述所有轮次）都会关闭它，并在寻呼结束或失败后恢复。这样寻呼只需约一秒（2026-11-02 在 PS5 Pro 上测得 0.2-1.4 秒）。轮次之间不再有监听窗口：无人应答的寻呼最多 3 x 12 秒即告失败，而不是等待 20 秒让设备拨入。查询会关闭两个扫描：主机的寻呼扫描会让查询几乎得不到射频时间，因此这几秒内手柄无法连接主机。在停顿期间被强杀的副本会使寻呼扫描一直保持关闭，直到下次启动。适配器保持原样。

**入站连接**（`BtStack::poll`，连接请求）：只接受拥有配对文件的设备（作为链路的**主设备**，见下文）；其他设备只记录日志并交给主机处理。即使目标在此期间发生变化，来自已配对设备的连接完成事件也会被接受。新链路会重置认证、加密、信用和在途状态。随后 `BtStack::adoptIncoming` 执行 `encryptLink`。

**角色。** 连接以主设备角色被接受（`Accept Connection Request`，role 0）。若采用默认设置（保持从设备），主机在音响的微微网（piconet）中是从设备，同时又是其控制器微微网的主设备，芯片必须在两者之间分配时间。在 Slim 上，先于音响连接的 DualSense 在连续两次测试中分别串流 22 秒和 126 秒后掉线（`reason 0x08`，监控超时）；测试前没有占用任何主机自身的资源，因此这不是 [第 12 节](shared-chip.md#12-the-controller-is-shared-with-the-console) 所述影响的后果。采用主设备角色（通过 `Role Discovery` 确认，日志为 `link role: ... we are the master`）时，同样的配置在运行游戏和音频的情况下持续 4.5 分钟无掉线；目前只有一次运行，尚未证实。

**`encrypt_link`**：发送 Authentication Requested，最多等待 18 秒完成认证，并每 5 秒重发一次请求作为提醒。耳机只有在链路建立几秒后、查看过 SDP 记录才会自行开始配对；在此之前应答是「no answer」或「LMP error transaction collision」——冲突表示已有事务正在进行，因此不算失败。在共用芯片上，主机的读取也会拿走部分配对事件，这是重复发送的另一原因。错误的密钥不会重试。随后等待链路自行加密（对已有密钥的设备等待 0.5 秒，新配对后等待 4 秒），并用 Set Connection Encryption 强制加密一次（10 秒）；新配对在耳机侧需要一点时间稳定。WH-CH720N 和 Redmi Buds 从不自行加密，Creative 音响则在 0.2 秒内完成；以前对所有设备都等待 2 秒，使每次连接都多花这么久（2026-10-30）。使用已存密钥认证失败会删除该配对。链路的包类型交给控制器决定：在 Slim 上曾尝试加密后立即用 Change Connection Packet Type 强制多时隙类型，结果在大多数会话中音响一秒后就掉线（reason 0x08）；去掉该操作后，4 次重连全部正常。

**配对**：PIN 请求以 `0000` 应答，IO capability 为 `NoInputNoOutput`，用户确认自动应答。链路密钥通知会写入 `bond-<ours>-<theirs>.key`（类似电视的设备不保存）。

**日志中的耗时**：一次连接的时间花在哪里，可以从三行日志中读出，每行秒数保留一位小数（每条日志还带有当天时间）：

- `connect: paging N s, security N s`（`BtStack::connectTo`；安全步骤失败时附加 `(failed)`，寻呼放弃时为 `connect: no link after N s`），对于主动拨入的设备则为 `connect: security N s`。寻呼时间包含各轮寻呼。
- `connect: link N s, audio N s, until the stream N s`（`Service::runSession`，在串流开始前）。audio 部分是 AVDTP 设置，对于主动拨入的设备，还包含启动该流程所花的时间。
- 各轮次本身的行（`connection: no answer (try N)`）以及 AVDTP 的日志（[第 9 节](audio.md#9-a2dp-setup-a2dpsessionstart-a2dpsessiononsignal)）展示了这些总时长内部发生的事情。每条 AVDTP 信令都会记录其起始字节，我们的记为 `avdtp: > command 0x01 label N: <hex>`，设备的记为 `avdtp: < command|answer ...`（不是单包的帧记为 `unreadable`），因此保持沉默的设备只会显示 `>` 而没有随后的 `<`。

**断开**（`BtStack::disconnect`）：断开当前句柄，取消任何待处理的 Create Connection，重置链路状态并重新开启寻呼扫描。如果设备在断开过程中已经再次拨入（通过连接代际编号计数），该新链路会保留给下一次会话。

## 7. 事件/ACL 循环与 L2CAP（`BtStack::poll`）

`poll(ms)` 是所有蓝牙工作的核心；每一处等待都会调用它：

- `IHciTransport::pump`，然后处理环形缓冲区中的 **HCI 事件**（连接、断开、认证、加密、Command Complete/Status、Number of Completed Packets、PIN/链路密钥/IO capability 请求、查询结果）。
- **ACL 数据包**被重组为 L2CAP 帧（最多 4 KB），并按通道 id 路由：
  - CID 1：信令（connect/configure/disconnect/echo/information 请求）。耳机打开的通道在这里被接受，前提是 PSM 已通过 `bindInbound` 绑定（AVDTP `0x19` 和 AVCTP `0x17` 在空闲时绑定，见 [9](audio.md#9-a2dp-setup-a2dpsessionstart-a2dpsessiononsignal) 和 [9a](audio.md#9a-the-headsets-volume-avrcp-coreaudioavrcp) 节；最多两个 PSM，重复绑定同一 PSM 会替换其通道）。我们的 configure 请求每 6 秒用新 id 重发一次。在主机芯片上，应答可能很慢或被主机拿走，因此改为每 4 秒用相同 id 重发（新 id 可能被当作第二次配置），一旦设备发来自己的配置请求就不再重发，再过 4 秒即认为我们的请求已被接受。设备打开的通道不适用这一规则：它们的单次请求不会重发。设备自身的配置请求同样可能丢失。在大多数通道上，设备侧通道仍会保持打开并被直接使用，无需该请求；关闭后重新请求会得到「no resources」（设备仍持有通道）的应答，从未奏效。**A2DP 媒体通道是例外**：没有设备的配置，它根本不承载音频（日志中每个数据包都显示为缺少完成报告），因此 `openChannel` 被要求在此通道上必须有该配置，否则设置失败。此芯片上的每条信令命令都会记录（`l2cap: >` 和 `l2cap: <`，附字节内容）。
  - CID `0x50`：SDP（`sdp_handle`）。
  - 其他：已注册通道的帧处理函数。
- tick 每秒运行一次；服务用它发布状态快照，并在串流期间响应停止请求。
- **流控**：ACL 信用计数器加上在途数据包的时间戳。只有信用充足且未确认数据包不超过 5 个时 `canSend` 才为真；31 ms 后仍无完成报告的数据包计为已完成（记为「completions assumed」）。将限制设为 3 个数据包和 100 ms 会把串流限制在约 40 包/秒；44.1/48 kHz 串流需要 49-53 包/秒，在这些限制下 Slim 每 10 秒会丢失约 20 ms 音频。

通道 API：`openChannel`（一次连接请求，然后每 6 秒发送配置请求，直到通道 `up` 且 `configured`）、`closeChannel`、`bindInbound`。连接请求不会重发：耳机要么应答要么拒绝，而拒绝在同一链路上不会自行消失（实测 30 秒内 15 次尝试全部被拒），因此设置失败只能通过重新拨号解决。`requirePeerConfigure` 标志使缺少设备配置时判定为失败（主机芯片上的媒体通道）。设备打开的通道在设备完成配置后即视为 `up`，即使它从不应答我们的配置请求：这可以避免我们向已打开的 PSM 再开一条通道。

## 8. SDP（`core/bluetooth/sdp_server.cpp`）

一个最小的 SDP 服务器，让耳机把我们识别为 A2DP 音源：支持 Service Search、Service Attribute 和 Service Search Attribute PDU。共四条记录：

- `0x10001`：服务类 A2DP Source（`0x110a`）、协议列表（L2CAP/AVDTP）、profile（`0x110d`）、名称 `Sono`。可通过 `0x110a`、`0x110d`、`0x0019`、`0x0100` 和 `0x1002` 找到。
- `0x10002`：服务类 A/V Remote Control（`0x110e`）和 A/V Remote Control Controller（`0x110f`）、协议列表（L2CAP psm `0x17`/AVCTP 1.4）、profile AVRCP 1.4、支持特性类别 2（绝对音量）。我们只是控制器，而且仅用于音量（[9a 节](audio.md#9a-the-headsets-volume-avrcp-coreaudioavrcp)）。可通过 `0x110e`、`0x110f`、`0x0017`、`0x0100` 和 `0x1002` 找到。
- `0x10003`：PnP Information（`0x1200`）、profile DI 1.3、通用标识（Linux Foundation 的厂商和产品 id，USB-IF 厂商 id 来源）。属性 id 采用 Device ID profile 的定义：`0x201` 厂商、`0x202` 产品、`0x203` 版本、`0x204` 主记录、`0x205` 厂商 id 来源。耳机会先查询它；WH-1000XM5 会搜索它。可通过 `0x1200` 和 `0x1002` 找到。
- `0x10004`：服务类 A/V Remote Control Target（`0x110c`），协议和 profile 与 `0x10002` 相同，支持特性类别 1。耳机在查询标识记录后会搜索它，并立即打开我们的 AVCTP 通道而不再等待；来自它的命令会被应答「not implemented」，音量通知则由我们读取。可通过 `0x110c`、`0x0017`、`0x110e`、`0x0100` 和 `0x1002` 找到。

只要模式（pattern）列出了记录中的任意一个 UUID，就算匹配该记录，因此搜索 L2CAP 或公共浏览组会找到全部记录。
