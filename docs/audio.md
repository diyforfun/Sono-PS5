# 音频

采集、A2DP 设置、耳机音量和串流循环。

## 3. 音频采集（`core/audio/avcap_capture.cpp`、`platform/ps5/avcap_library.cpp`）

- **职责划分。** `AvcapLibrary`（platform，仅主机端）加载库、查找入口点并转发调用，同时构造 OpenAudio 的参数块；所有决策逻辑都在 `AvcapCapture`（core）中，位于 `IAvcap2`（`core/ports/avcap.hpp`）之后，测试用 `FakeAvcap`（`tests/unit/avcap_capture_test.cpp`）来模拟它。
- `sceKernelLoadStartModule` 加载 `/system/common/lib/libSceIpmi.sprx` 和 `libSceAvcap2.sprx`。
- `sceAvcap2*` 函数通过 NID 以 `kernel_dynlib_resolve(pid, handle, NID)` 解析（Initialize、Terminate、OpenAudio、Close、Start、Stop、ReadAudio）。
- `AvcapCapture::start`：Initialize -> OpenAudio（2 个声道，所有设备）-> `Start(handle)`。失败时会撤销所有步骤（失败的步骤会以相反顺序回滚它之前的步骤，且只回滚已完成的步骤）；错误码发生变化时会记录日志（当还没有游戏或音频时，出现「not available yet」是正常的）。
- `AvcapCapture::read` 返回由 8 字节（L/R float）帧组成的记录；`0` 表示没有新数据或环形缓冲区溢出（前 5 次会记录日志），`-1` 表示错误。
- `AvcapCapture::restart` 会关闭并重新打开；游戏退出后再次启动时，音频就是这样恢复的。采集在整个服务生命周期内只打开一次，并在两次串流之间持续运行。

## 9. A2DP 设置（`A2dpSession::start`、`A2dpSession::onSignal`）

AVDTP 有两个角色：发起方（INT）发送命令，接受方（ACP）应答。通常音频源是 INT。某些耳机和音响自行重连时也会充当 INT；拒绝它们的命令会导致其关闭通道。两种方式都支持：

**耳机驱动**（正在重连的耳机）：服务空闲时 `a2dp_listen` 绑定 PSM `0x19`，因此耳机的首个通道请求会被立即接受。入站命令由 `on_signal_frame` 应答：

| 命令 | 应答 |
|---|---|
| Discover | 接受，提供一个 SBC 源端点（seid 1） |
| Get Capabilities、Get All Capabilities | 接受，媒体传输 + SBC（在所请求的 signal id 下返回相同列表） |
| Set Configuration | 接受；采用耳机的 SBC 参数 |
| Open / Start | 接受 |
| 其他 | 通用拒绝 |

Get All Capabilities（`0x0c`，AVDTP 1.3，我们的 SDP 记录正是声明该版本）在 2026-10-30 之前一直被拒绝。WH-CH720N 收到拒绝后会改发 Get Capabilities；Redmi Buds 4 Lite 则不会，而是一直沉默，直到我们在 20 秒后放弃，因此它们发起的重连每次都失败（每次都是如此，[第 6 节](bluetooth.md#6-connections-and-pairing-corebluetoothbt_stack_linkcpp-bt_stack_inquirycpp) 的 AVDTP 跟踪记录展示了这一过程）。

当连接由耳机发起时，`A2dpSession::start` 首先最多等待十秒，等它建立信令通道：我们自己也会打开该通道，而此时发送的请求会被以「no resources」拒绝（2026-11-02 的日志显示这种拒绝导致一条又一条链路中断）。当连接由**我们**发起时，只等待一秒：如果主机在连接后什么都不做，Sony WH-CH720N 约八秒后会挂断，WH-1000XM5 两到三秒后挂断，而 Creative 音响要在这之后才打开通道。在这一秒之后，我们自己打开通道（`avdtp: signaling channel opened by us`），静默 1.5 秒后就接管（原来是四秒），如果我们的尝试失败，则回退为最多等待 17 秒让耳机来打开。这样两台设备都能从我们这一侧连接，耗时约十秒（使用外部适配器），串流以 48 kHz 启动。

`start` 等待耳机的 Set Configuration（只要耳机持续发送命令，无论多慢都会继续等待；只有静默四秒后才由我们接管，且等待从不超过二十秒：观测到其命令间隔可达两秒，而固定四秒的窗口会导致双方同时配置），随后用 `chooseA2dpParams` 从中推导出编码器参数，等待耳机的 Open 3 秒，若未收到则自行发送 Open（2026-11-02 的日志显示耳机配置好串流后在等我们），等待媒体通道（入站，最多 6 秒），再等待 300 ms 让耳机发送 Start，若没有则自行发送 `START`。信令通道一建立，PSM `0x19` 就绑定到媒体通道，因此提前打开媒体通道的耳机不会把它落到信令通道上。

**音频源驱动**（当耳机在 4 秒内没有任何动作时使用）：打开信令通道、`DISCOVER`、对 sink 执行 `GET_CAPABILITIES`、`chooseA2dpParams`、`SET_CONFIGURATION`、`OPEN`、媒体通道（耳机在 1.5 秒内打开，否则由我们打开）、300 ms、`START`。Start 必须被接受：若得到不理想的应答，就结束设置，而不是向一个失效的端点串流。

`chooseA2dpParams(caps, quality)`：优先 48 kHz，否则 44.1 kHz；优先 Joint Stereo，否则 Stereo；块长度 16 > 12 > 8 > 4；支持时选 8 个子带；支持时选 Loudness 分配，否则选 SNR；**bitpool 40**（普通）或 53（高音质，[12b 节](shared-chip.md#12b-starting-the-radio)），两种情况下都会限制在 sink 支持的范围内。

`A2dpSession::stop` 发送 `CLOSE` 并关闭媒体通道和信令通道。`a2dp_reset` 在两次会话之间清除通道以及所有耳机驱动的状态。

**主机芯片上的应答丢失。** 一次 WH-CH720N 测试（2026-10-31）显示 AVDTP 应答从未到达我们：Open 和 Start 只有在 8 秒后重发请求时才有回应，而重复的 Set Configuration 被以 `0x13`（占用中）拒绝，导致该次尝试结束。在我们 16 次读取中，大约每 17 次就有一个 ACL 数据包被主机拿走。因此 `A2dpSession::command` 只请求一次并等待（此芯片上 4 秒，适配器上 10 秒）；迟迟不来的应答会终止设置。请求不会重发，丢失的应答也绝不会被当作接受：那些这么做的运行，其串流都是损坏的（`reports missing` 随每个数据包递增）。设置失败时通过重新连接来解决（页面此时会提示 `audio setup failed; press Connect again`）。

耳机也可能在我们询问它时自行启动设置（同一次运行中出现过：它在我们发送 Get Capabilities 期间发出 Set Configuration 和 Open，而我们的请求被以 `0x31` 拒绝）。在此芯片上，这种情况会跟随对方（`followPeer`），而不是结束尝试；它的 Open 会立即绑定媒体通道，因此它随后打开的通道不会落到仍绑定该 PSM 的信令通道上。出于相同原因，我们自己的 Open 会在发送前就绑定媒体通道：即使 Open 的应答被主机拿走，设备仍会打开该通道。

**没有耳机配置请求的媒体通道不承载音频。** 2026-11-02 的 WH-1000XM5 运行显示 `no configure request from the peer, continuing anyway` 之后，534 个数据包中有 516 个 `reports missing`：每一帧媒体数据都被耳机侧丢弃。因此在主机芯片上，`openChannel` 被要求必须收到设备自身对媒体通道的配置请求，否则设置失败（等待再次 Connect），而不是向其中串流。适配器保留旧行为。

## 9a. 耳机音量（AVRCP，`core/audio/avrcp.*`）

**状态：在主机上已与 WH-CH720N、Creative Stage Air V2、Redmi Buds 4 Lite 和 WH-1000XM5 配对其工作：滑块能明显改变音量，耳机按键会移动滑块并显示提示消息。在 2026-11-02 的 PS5 Pro 测试（MediaTek `0e8d:3605`）中，WH-1000XM5 的滑块在每次串流中都出现。尚未在不支持绝对音量的耳机上测试（该路径仅有 PC 测试覆盖）。**

它的功能：在页面上显示耳机自身的音量，允许页面设置音量，并播报通过耳机按键所做的更改。它只控制耳机音量：主机的音量和采集到的 PCM 从未被改动。不上报音量的耳机不会显示滑块，也不会有提示消息，其本地按键照常工作。

AVRCP 绝对音量：我们是控制器（SDP 记录 `0x110e` 和 `0x110f`，[第 8 节](bluetooth.md#8-sdp-corebluetoothsdp_servercpp)），耳机是目标设备。AVCTP 通道（L2CAP psm `0x17`）与 A2DP 相互独立；这里出任何问题只意味着「没有音量控制」，绝不会导致串流丢失。

- `Avrcp::listen` 在空闲时绑定 psm `0x17`。耳机在检索我们的 `0x110c`（现在也是我们提供的，[第 8 节](bluetooth.md#8-sdp-corebluetoothsdp_servercpp)）和 `0x110e`（我们的）SDP 记录后，会在几秒内自行打开通道。
- `Avrcp::start` 在 A2DP 媒体通道建立后调用：记录链路已就绪并立即返回，因此绝不会阻塞串流。耳机会检索我们的 `0x110c` 和 `0x110e` 记录，几秒后自行打开通道。当在该链路上观察到这种检索时（SDP 服务器会记录），`start()` 和 `service()` 都不会请求该通道：这样的请求会被以「no resources」拒绝，并可能阻止耳机打开自己的通道（2026-11-02）。没有观察到检索时，`service()` 在六次 tick（约 6 秒）后请求一次。音量注册（针对 VOLUME_CHANGED 的 `REGISTER_NOTIFICATION`）在通道建立后立即发送；其应答携带 0-127 的音量值，每次 `changed` 都会以新的注册来应答，因为一次注册只会触发一次。如果耳机既不打开通道又拒绝我们打开，该链路就没有音量；不会重试，下一条链路会再次尝试。
- `Avrcp::service` 由每秒一次的 tick 驱动：如果耳机较晚才打开通道，它会补发注册；并发送页面要求的 `setVolume()` 音量值（`SET_ABSOLUTE_VOLUME`，耳机会以 `ACCEPTED` 应答并返回它采纳的音量）。状态接口上的音量最多可能滞后一秒；页面在拖动时先显示用户选中的值，等耳机回传一致或请求超时后才改回设备值，所以滑块和百分比不会「不跟手」。
- 在耳机告知音量之前，`volume()` 返回 -1；页面和 API 将 -1 视为「无音量控制」。链路断开时该值会被清除。
- 链路之间不保留任何记忆：每条链路都会再次询问耳机，因此只因时机不佳而被拒绝，最多影响一条链路。拒绝通道、拒绝注册或未实现注册的耳机，在该链路上将没有音量（`volume()` 为 -1，无滑块，无提示）。每条链路只发送一次注册，因此被拒绝后不会重试。
- 在 CH720N 上，耳机发送了它自己的命令（针对播放状态和曲目变化的 `REGISTER_NOTIFICATION`、`GET_PLAY_STATUS`），仿佛我们是一个播放器。这些命令会被记录并以 `NOT_IMPLEMENTED` 应答；链路和串流保持原样。
- `Service::announceVolume` 由 tick 驱动：当音量变化不是页面所请求的值时，会显示屏幕提示消息「Headset volume N%」（耳机音量 N%）。最多每秒一次，因此长按按键只会显示最后的值。链路建立后的第一个值不会播报。
- 日志行：`avrcp: the headset opened the channel`、`avrcp: channel opened by us`、`avrcp: headset volume N of 127`（音量变化时）、`avrcp: no volume control on this link (...)`，其他情况为 `avrcp: answer, type T pdu P: <hex>`。

帧结构（`avrcp::buildRegisterVolume`、`buildSetVolume`、`parse`）：AVCTP 头（标签、单包、命令或响应、profile `0x110e`），然后是 AV/C（命令类型、子单元 panel `0x48`、厂商自定义操作码）、蓝牙 SIG 公司 id `00 19 58`、PDU id（`0x31` REGISTER_NOTIFICATION、`0x50` SET_ABSOLUTE_VOLUME）、包类型和参数长度。

## 10. 音频串流循环（`A2dpStreamer::run`）

编码器已设置好；每个数据包最多放入 8 个 SBC 帧（受耳机 MTU 和 ACL 大小限制）。循环持续运行，直到链路断开、媒体通道关闭或收到停止请求：

1. **采集状态。** 没有采集时，队列会按实际时间填入静音（以免串流停滞），并每 500 ms 尝试一次 `AvcapCapture::restart`。有采集时，则读取记录。
2. **FIFO**（24000 个立体声帧，int16）：48 kHz 浮点数被限制在 +-1 范围内并按 32767 缩放。44.1 kHz 的 sink 则进行线性重采样。采集出错时重置 FIFO 并进入等待状态。
3. **延迟修剪：** 如果 FIFO 超过约 50 ms（rate/20），超出的部分会被丢弃（记为「trimmed」）；这使串流落后不超过约 160 ms。
4. **封包：** 当队列中攒够一个数据包的样本且 `canSend()` 为真时，发送一个数据包。当发送进度领先实际时间超过 25 ms 且 FIFO 低于 80 ms 时暂停发送；FIFO 达到 80 ms 或更多时取消速率限制。一个数据包由 12 字节 RTP 头（v2、PT 96、seq、timestamp = 已发送样本数、SSRC 1）+ SBC 帧数字节 + SBC 帧组成，通过 `BtStack::send` 发送到 L2CAP 媒体通道。
5. 发送后调用 `poll(0)`，否则调用 `poll(2)`，以便处理事件和信用。
6. 每 10 秒记录一行状态（数据包数、队列毫秒数、修剪数、溢出数、重启数、信用、推定的完成数、丢失的报告数）。相同的数字也供 `/api/status` 使用。
