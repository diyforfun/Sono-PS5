# TODO

待办工作。

## 17. TODO

产品

- 记住设置：USB 适配器、启动时开启射频和音质已完成（[12b 节](shared-chip.md#12b-starting-the-radio)）；通过寻呼重连上次使用的设备尚未实现，且实测耳机都没有这个需求。
- 耳机音量（[9a 节](audio.md#9a-the-headsets-volume-avrcp-coreaudioavrcp)）：WH-1000XM5 现在可用（2026-11-02 的 PS5 Pro 运行中每次串流都出现滑块）；尚未在不带音量控制的耳机上测试。不需要媒体按键（播放/暂停）。
- 采样率尚不可选；需要比线性重采样更好的重采样器。
- 更快的 Connect。使用 USB 适配器和已知设备测得（2026-10-30）：Sono 主动连接需 5-8 秒，耳机自行连接需 2-3 秒；其余时间是 AVDTP 设置中的等待（[第 9 节](audio.md#9-a2dp-setup-a2dpsessionstart-a2dpsessiononsignal)），而 WH-CH720N 的 8 秒超时使得这些等待无法缩短。新配对时耗时 1 分 45 秒（2026-10-21）。在内置芯片上约需 105 秒；经过 [6](bluetooth.md#6-connections-and-pairing-corebluetoothbt_stack_linkcpp-bt_stack_inquirycpp)、[7](bluetooth.md#7-eventacl-loop-and-l2cap-btstackpoll) 和第 9 节的改动后，寻呼只需 0.3-0.7 秒，到出声需 14-30 秒（2026-10-31，WH-CH720N 和 Creative，几次连接）。自 2026-11-02 起，寻呼全程保持主机的扫描关闭，且轮次之间不再等待 20 秒；2026-11-02 的日志（PS5 Pro，WH-1000XM5）显示寻呼 0.2-1.4 秒，按 Connect 后 13.0-16.5 秒出声，其中大部分仍是 AVDTP 设置。

安全性

- API 没有身份验证。已完成：页面上的开关可将其限制为仅本机访问（[第 2 节](program.md#2-web-interface-servicewebcpp-webindexhtml)）。未完成：网络开放情况下的令牌机制；目前没有人需要它。

主机与硬件

- 在主机上用内置芯片运行新的传输层（`UsbHciTransport` 基于 `UgenDevice`）和 USB 目录；外部适配器已经运行过它们。传输层的决策已在 PC 上测试，`Ps5UsbDirectory` 没有。
- 其他适配器：只有 Realtek USB 系列有固件上传器（`core/bluetooth/firmware.*`）。Broadcom `.hcd`（`0xfc4c`/`0xfc4e`）、Intel `.sfi`/`.ddc` 和 MediaTek 各需自己的加载器。采用厂商自定义 class（`ff/01/01`）的 Broadcom 系列适配器尚未测试；描述符查找只接受 `e0/01/01`。
- 超过 21 分钟的长时间运行、其他音响，以及采集与 Remote Play 同时运行。
- 内置芯片（2026-11-01/02；PS5 Slim 和 PS5 Pro CFI-7119，MediaTek `0e8d:3605`）：在 Slim 上 Creative 连接 2 次成功 2 次，WH-CH720N 连接 7 次成功 2 次，而更早一次运行是 4 次全中；同一小时内 USB 适配器连接 9 次全部成功，因此问题不在耳机。在 Pro 上（2026-11-02，WH-1000XM5）：新配对以一次 A2DP 设置失败告终，下一次 Connect 即成功串流；之后两次断电重启后的重连都一次成功，耳机自行打开了 AVDTP 信令通道，且每次串流都出现音量滑块。此芯片上仍待解决的问题：断开后旧链路会一直保留到控制器监控超时（`0x08`），因此期间的 Connect 会以 `0x0c` 失败，旧句柄的 ACL 仍以 `ACL from handle ... before a link of ours` 到来；仍有 2-8% 的 ACL 数据包丢失（`reports missing`）；第一条链路关闭时第二台设备拨入的情况。
- 内置芯片已在 PS5 Slim 和 PS5 Pro（CFI-7119，MediaTek `0e8d:3605`）上测试；仍需要初代厚机 PS5（README 的 Contributing 部分）。其他机型的芯片布局不同（代码注释中的 `0x82/0x01` 布局），且固件 12.40 上主屏幕条目所需的 `AppInstallTitleDir` 缺失。
- 屏幕通知以「Debug:」开头。修改请求字段、类型和设备都未能去掉它（2026-10-30）；该提示由系统 shell 的 JavaScript 绘制，因此保持原样（仅影响外观）。
- 共用芯片：对 `/dev/bt` 做出响应不可行，因为主机只上报它自己看到的事件（[12e 节](shared-chip.md#12e-listening-to-devbt-2026-10-30)）。串流时减少挂载的读取次数尚未尝试。接口 3 承载什么尚不清楚。

代码与测试

- 剩余的主机适配器（`UgenDevice`、`AvcapLibrary`、`Ps5UsbDirectory`、`Ps5AppInstaller`、通知和进程查找）只负责转发调用，没有 PC 端测试；其行为在主机上验证。采集和 HCI 传输的决策逻辑位于 `core`，并有测试覆盖。
- 发布版本由 `.github/workflows/release.yml` 在 `main` 上推送 `v*` 标签时构建（它使用固定版本的 SDK 运行 `make release`）；`make clean release` 可手动完成同样的工作（见 README）。源代码采用 GPL-3.0-or-later（`LICENSE`），因此发布时必须同时提供源代码：本仓库中的标签即包含源代码，需用 `--recurse-submodules` 克隆（GitHub 为标签提供的源码归档不含子模块，因此 README 指向克隆方式）。SDK 自身的 `LICENSE` 已核实（2026 年 10 月）：纯 GPL-3.0，无链接例外，因此 GPL 是必需而非可选项。
