# Sono 架构

开发者文档：程序的构建方式以及关于主机的调研成果。安装和使用 Sono 请参见 [README](../README.md)。

这是一个 PS5 payload：捕获主机的音频混音（Remote Play 使用的那一路），用 SBC 编码，再通过主机的 USB 蓝牙控制器以 A2DP 串流到蓝牙耳机或音响。它不触碰系统自身的蓝牙协议栈（DualSense 等），而是与其共用控制器，直接收发原始 HCI。

- [蓝牙协议栈与音频链路](bluetooth.md)
- [A2DP / SBC 音频](audio.md)
- [USB 适配器与固件](adapter-firmware.md)
- [共享无线电注意事项](shared-chip.md)
- [主屏幕入口](program.md)
- [设计与未完成项](design.md)、[待办](todo.md)

主机构建：依赖已内置，直接 `make`；测试用 `tests/run.sh`。
