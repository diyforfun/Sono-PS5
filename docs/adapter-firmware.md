# 适配器固件

上传某些 USB 适配器所需的固件。

## 5a. 适配器固件（`core/bluetooth/firmware.*`、`realtek_firmware.*`）

某些 USB 控制器会以功能受限的 ROM 启动：它们能被枚举、响应 HCI、出现在适配器列表中，但在主机上传补丁之前射频无法扫描。`Read Local Version` 会给出芯片系列（`firmwareFamily`，按厂商划分）。目前只有 Realtek 有上传器；CSR 直接从 ROM 运行，Broadcom、Intel 和 MediaTek 会被记录为「尚不支持」并保持原样启动，因为它们的许多适配器无需补丁也能工作。

对于 Realtek USB 系列，`realtek_firmware.cpp` 中的表项匹配（LMP 子版本、HCI 修订版和版本，与 `btrtl` 的匹配方式一致；HCI 版本为 0 表示通配符，RTL8761CU 行使用了它）意味着芯片仍处于 ROM 模式；上传后这些数值会变化，因此再次启动时跳过该步骤。若芯片不匹配任何表项，则先发送 `0xfc66`（丢弃厂商补丁），并在 200 ms 后重新读取版本（与 `btrtl` 一样）；如果仍然无法识别，就按原样启动。流程如下：

1. `Read ROM version`（`0xfc6d`）。
2. 从 `RTL_SEC_PROJ`（`0xfc61`）读取安全 key id。
3. 通过 `IFirmwareStore` 从 `/data/sono/firmware/` 读取 `rtl8761bu_fw.bin`（以及可选的 `rtl8761bu_config.bin`）。RTL8852C 优先使用 `rtl8852cu_fw_v2.bin`，找不到时回退到 `rtl8852cu_fw.bin`。
4. 解析容器：检查末尾的扩展签名，并确认其 project id 属于该芯片（用于其他 Realtek 芯片的文件会被拒绝）。`Realtech` v1：补丁表；保留芯片 id 为 `romVersion + 1` 的补丁，并把文件版本写入其最后四个字节。`RTBTCore` v2：段与子段；保留属于此 ROM 版本的段，按优先级插入（优先级相同时按文件中的逆序插入，与 `btrtl` 一致）。对于 key id 非零的芯片，只保留带有该 key id 的安全子段，且不使用配置文件；没有 key id 时跳过安全段，并追加配置数据块。
5. 用 `0xfc20` 以 252 字节分片发送（一个索引字节，由于 `0x80` 表示结束，`0x7f` 会回绕为 `1`，最后一个分片设置 `0x80`），每次只发送一条命令。
6. 执行 HCI Reset，然后继续正常的初始化流程。

文件缺失或不可用时，`start()` 会报错并给出文件名和目录，而不会留下一个无法扫描的适配器。上传失败时会提示拔下并重新插入适配器，因为芯片会保留它已接收的部分补丁。解析器和分片器都是纯函数，HCI 接口只有四个函数的 `FirmwareHci`，因此它们可以在 PC 上运行；`BtStack` 提供 `hciSync`、`cmd`、`poll` 以及最近一次 Command Complete。

目前只有 RTL8761BU 经过硬件运行验证。其他表项（包括补丁来自 key-id 安全段的安全启动型号）走的是与 `btrtl` 相同的路径，但尚未测试。

上传器不在主机相关代码中：它位于 `core`，通过 `IFirmwareStore` 读取文件，其主机端实现是 `FileFirmwareStore`（`/data/sono/firmware`）。`installFirmware` 负责按芯片系列分派；Broadcom/Intel/MediaTek 加载器应作为新模块和此处的一个分支实现，而不是改动传输层或协议栈。
