<div align="center">

<img src="assets/icon0.png" alt="Sono" width="160" />

# Sono PS5

<h3>PS5 蓝牙音频控制台 · 单页极简界面</h3>

</div>

Sono 是一款用于 PS5 的蓝牙音频载荷。界面只有一个页面：设备状态、音量、音质、耳机配对、适配器选择、射频开关、日志与设置按顺序排列，无需切换选项卡。底层蓝牙协议栈、SBC / LDAC / LHDC v5 / A2DP 音频与 USB 驱动保持原样。

## 功能
- 支持Sony LDAC 48 kHz 立体声、最高 990 kbps，自适应码率。
- 支持 LHDC v5 48 kHz 立体声与自适应码率。
- 编码自动/手动选择（自动 / SBC / LDAC / LHDC v5），自动优先高音质编码；
- 支持5段均衡器与夜间模式，设置自动保存。
- A2DP 音频串流、SBC 编码、AVRCP 音量
- 扫描 / 配对 / 连接 / 回连 / 取消配对
- 主机内置芯片或 USB 蓝牙适配器（含 Realtek 固件上传）
- 普通 / 高音质两档
- 开机自动连接、休眠唤醒后自动重开蓝牙适配器并回连
- 局域网或仅本机访问
- 实时状态与日志、主屏幕入口；图标点击可自动拉起未运行的 Sono（需 elfldr 监听 9021）

## 界面预览

直接在浏览器打开 `web/index.html` 会自动进入演示模式，可查看全部布局与交互。上机时从主屏幕入口或 `http://<主机IP>:8686` 访问真实页面。

<img width="644" height="824" alt="image" src="https://github.com/user-attachments/assets/fe605274-43c9-441c-9922-465ab99b381e" />

## 构建

主机单测：

```sh
tests/run.sh plain
```

PS5 载荷（macOS 示例）：

```sh
export TOOLCHAIN=/path/to/ps5-payload-sdk/bin
export LLVM_CONFIG=/path/to/llvm-config
make -j8
make clean release
```

发布版位于 `build/release/sono.elf`，校验文件为 `sono.elf.sha256`。

## 安装

```sh
nc --send-only <主机IP> 9021 < build/release/sono.elf
```

启动后可在主屏幕的 Sono 条目打开页面，端口固定为 `8686`。首次运行会把自身副本存到 `/data/sono/sono.elf` 并让浏览器缓存页面；之后即使 Sono 没有运行，点主屏幕图标也会由缓存页面通过 elfldr（9021）自动把它拉起。

## 目录

| 路径 | 说明 |
| --- | --- |
| `src/core/` | 蓝牙协议栈、A2DP 音频、射频状态机 |
| `src/service/` | 状态机、HTTP 服务、日志、主屏幕入口 |
| `src/platform/ps5/` | 仅此目录与主机系统交互 |
| `src/platform/posix/` | 主机测试用的文件与网络实现 |
| `web/index.html` | 单页控制台界面，含演示模式 |
| `third_party/sbc/` | 内置的 BlueZ libsbc 2.2 |
| `tests/` | gtest/gmock 主机测试 |

## 许可

GPL-3.0-or-later。详见 [NOTICE](NOTICE)。
