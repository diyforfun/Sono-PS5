# 程序

程序如何启动、Web 界面、日志、线程和主屏幕条目。

## 1. 顶层（`app/main.cpp`、`service/service.cpp`）

```
log file -> lock (flock)
  -> AvcapLibrary::load, AvcapCapture::start   prepare audio capture
  -> Service::run
       HttpServer::start HTTP server thread
       loop: idle / scanning / connecting / streaming, driven by commands
             and by headsets dialing in; the radio (BtStack::start) is
             opened when the user starts it ([section 12b](shared-chip.md#12b-starting-the-radio))
  -> AvcapCapture::close
```

- `/data/sono/sono.lock` 通过 `flock(LOCK_EX|LOCK_NB)` 加锁，确保只有一个副本运行。如果锁已被占用，新副本会通过内核进程列表（`sysctl(KERN_PROC_PROC)`，`platform/ps5/process_identity.cpp`）查找名为 `sono.elf` 的现有进程（elfldr 会以上传的 ELF 本身命名注入的进程，即 `ki_comm`）——不通过 HTTP，因此即使旧副本的 Web 服务器尚未启动也能生效。它向该进程发送 `SIGTERM`，旧副本对此的处理与 `POST /api/quit` 完全相同（完成正在运行的任务后停止），并最多等待 100 秒获取锁。只有拿到锁之后（旧副本已消失或从未存在），本副本才会对自己调用 `thr_set_name`——这样在其运行期间，查找时永远不会有两个进程可供选择。
- `/data/sono/` 中的文件（`main.cpp`、`FileBondStore`、`SettingsFile`）：`sono.log`、`sono.lock`、`settings`（[12b 节](shared-chip.md#12b-starting-the-radio)），以及每个已配对设备各一个 `bond-<ours>-<theirs>.key`（23 字节：地址 6、链路密钥 16、密钥类型 1）和 `bond-<theirs>.name`（[12b 节](shared-chip.md#12b-starting-the-radio)），以及扫描时学到的 `bond-<theirs>.cod`（Class of Device，6 位十六进制，用于区分耳机/音响图标）。
- 启动顺序是日志、锁、采集、`Service::run`；关闭顺序相反（在关闭射频之前，HTTP 服务器先停止并等待在途请求完成）。每一项都在一个类中管理自身状态；唯一的全局变量是指向日志接收器的指针（`setLogSink`）。

### 服务状态

| 状态 | 含义 |
|---|---|
| `idle` | 寻呼扫描开启；主动拨入的已配对设备会被自动接受 |
| `scanning` | 查询运行中（30 秒）；结果列在 UI 中 |
| `connecting` | 寻呼或接管入站链路、建立安全连接、设置 AVDTP |
| `streaming` | 音频正在传输；设备离开或执行 `disconnect` 时结束 |

一次会话（`Service::runSession`）要么主动外连（`BtStack::connectTo`，由 UI 发起），要么接管入站链路（`BtStack::adoptIncoming`），然后依次执行 `A2dpSession::start` -> `A2dpStreamer::run` -> `A2dpSession::stop` -> `BtStack::disconnect`，重置 AVDTP 状态并返回 `idle`。

## 2. Web 界面（`service/web.cpp`、`web/index.html`）

一个 accept 线程（每 200 ms 轮询一次，以便及时注意到停止请求）；每个连接由一个短生命周期的线程处理（浏览器会保持空闲套接字，不能阻塞其他连接），最多同时 8 个，通过 compare-and-swap 预留槽位。`stop()` 先停止接受连接，再等待在途请求完成。端口固定为 8686；被占用时 `start()` 每 2 秒重试一次（网络就绪后服务也是这样启动的）。没有身份验证：默认监听所有地址，因此局域网内任何人都可以使用；页面可以将其限制为仅本机（`POST /api/network`，见下文）。客户端在应答写出前挂断不得导致程序退出：应答以 `MSG_NOSIGNAL` 发送（macOS 上为 `SO_NOSIGPIPE`），因为默认的 `SIGPIPE` 会杀掉整个 payload。

| 端点 | 用途 |
|---|---|
| `GET /` | 嵌入的控制页面 |
| `GET /api/status` | 状态、消息、当前对端、耳机的 `volume`（百分比，无音量时为 -1）、串流数据（采样率、包/秒、队列） |
| `GET /api/devices` | 扫描结果加上已配对设备，带 `bonded`/`connected` 标志 |
| `GET /api/log?since=N` | 来自环形缓冲区（300 行）的日志行 |
| `POST /api/scan` | 启动 30 秒查询 |
| `POST /api/connect?addr=AA:BB:CC:DD:EE:FF` | 连接设备（没有配对信息时先配对） |
| `POST /api/disconnect` | 结束串流并断开链路 |
| `POST /api/forget?addr=...` | 删除设备的配对文件 |
| `POST /api/autostart?on=1\|0` | Sono 启动时自动打开当前使用的 USB 适配器所对应的射频（[12b 节](shared-chip.md#12b-starting-the-radio)）；要求射频已开启且使用 USB 适配器，否则返回 `409`；`on=0` 始终可用；`/api/status` 显示 `radio.autostart` |
| `POST /api/network?v=lan\|local` | 谁可以打开页面：`lan`（默认）允许通过主机的所有地址访问，`local` 仅允许回环地址，供主机自带浏览器（主屏幕条目）使用；保存在设置文件中（`network=`）；射频线程会在应答发出后立即重启服务器，因此应答仍能送达，但此后电脑或手机将被拒之门外；`/api/status` 显示 `network` |
| `POST /api/quality?v=0\|1` | 下一次串流的音质：0 普通（bitpool 40），1 高音质（bitpool 53）；保存在设置文件中；`/api/status` 显示 `quality` |
| `POST /api/volume?v=N` | 设置耳机音量，N = 0..100 百分比；仅在串流到会上报音量的耳机时有效（[9a 节](audio.md#9a-the-headsets-volume-avrcp-coreaudioavrcp)） |
| `POST /api/quit` | 停止服务 |

改变状态的调用只使用 `POST`。除非服务处于 idle 状态，否则 `scan`、`connect` 和 `forget` 会被拒绝。

## 11. 通知与日志

- `AppLog::notify` 直接在调用线程上调用 `sendNotification`（`sceKernelSendNotificationRequest`）。
- 屏幕上显示的内容保持简短：Web 服务器启动后显示 `Sono ready: open http://<ip>:8686`（地址来自网络接口，只显示不记录日志；没有地址时则指向主屏幕条目）、音频开始串流时显示 `Streaming to <device>`、条目安装或更新后显示 `Sono: home screen entry ready`，以及需要用户采取行动或知晓故障的消息（射频未启动及原因、采集不可用、另一个副本正在运行、「将设备关机再开机」）。细节（格式、bitpool、发现的设备）只记录在日志中。
- `AppLog::line` 先格式化日志行，然后在 `LogBuffer` 互斥锁下只操作内存（带编号的 300 行环形缓冲区，以及供文件使用的待写文本缓冲区）。文件由 `flush()` 写入，它带有自己的锁，由服务 tick 每秒调用一次并在关闭时调用，因此日志调用永远不会等待文件 I/O。崩溃最多丢失文件最后一秒的内容。不会写入主机内核日志：该日志与整个系统共用，Sono 的行（约为 25 秒观察期内内容的十分之一）只会让它更难阅读；要查看日志请使用页面或文件。
- 文件（`/data/sono/sono.log`，`LogFile`）以追加方式写入并保持较小体积：达到 512 KB 时变为 `sono.log.1`（替换之前的同名文件），并创建新文件，因此最多存在两个 512 KB 的文件。串流期间它每小时增长约 64 KB（每 10 秒一行状态）。
- 每行带有 `HH:MM:SS`（UTC）时间戳。消息使用固定前缀（`found ...`、`l2cap: ...`、`avdtp: ...`、`stream: ...`），便于比较不同运行之间的日志。

## 14. 线程、所有权与测试

| 线程 | 职责 |
|---|---|
| 射频（主线程） | `core/bluetooth/` 和 `core/audio/` 中的所有内容，以及服务状态机 |
| Web accept 线程 + 每请求一个线程 | 只处理 HTTP；绝不触碰射频 |

保证无竞态的规则：

- 射频状态由射频线程独占。其他线程只能通过三个边界对象访问它：`Service` 中的待处理命令和状态快照（一个互斥锁）、日志环形缓冲区（`LogBuffer`，有自己的互斥锁），以及少量原子标志和值（`m_quit`、`m_disconnectRequested`、`m_restartServer`、`m_askedVolume`）。串流循环通过 `Service::publishStream` 发布其数据（每秒几次，在服务互斥锁下），并轮询一个原子停止标志。
- ThreadSanitizer（`tests/run.sh thread`）会运行服务测试，包括 8 个客户端随机发送请求，以捕捉竞态。
- 射频线程除控制器本身外，不会休眠或等待 I/O。

测试：`tests/run.sh [plain|thread|address] [gtest filter]` 在 PC 上构建除 PS5 适配器以外的所有内容（CMake + Ninja，googletest 子模块），并运行 410 项测试：蓝牙协议栈使用假控制器和假音响（配对、寻呼、L2CAP、流控、AVDTP、串流循环），服务使用 gmock radio 和真实 HTTP（包括 8 个客户端随机发送请求），以及文件/日志/通知辅助模块。`src/platform/ps5/` 下的 PS5 适配器仅由主机端的 `make` 做编译检查。

## 15. 主屏幕条目

程序启动时（在射频打开之前），`AppShortcut::install` 会确保主机主屏幕上有一个条目，可在主机浏览器中打开 Web 界面。这正是 payload 管理器使用的机制：

- 标题目录 `/user/app/SONO00001/sce_sys/`，包含 `param.json` 和 `icon0.png`（图标嵌入在程序中，`tools/embed.py`）。`param.json` 带有 `"deeplinkUri": "http://127.0.0.1:8686/"`，因此启动该条目会让浏览器访问 Web 界面；并带有与 payload 管理器条目相同的 `"applicationCategoryType": 65536`。
- 页面声明 `manifest="sono.appcache"`，服务器以 `text/cache-manifest` 提供 `/sono.appcache`（缓存 `/`，注释里带版本号和页面哈希，任一变化都会让浏览器重新缓存）。浏览器因此在本机保留一份页面：即使 payload 没在运行，点图标仍能打开它。此时页面上的 `/api/status` 会失败，页面仅在 `127.0.0.1:8686` 上向 elfldr 请求一次 `GET http://127.0.0.1:9021/data/sono/sono.elf?args=serve&pipe=0&n=<nonce>`，把程序重新拉起，然后继续轮询直到状态恢复；局域网地址不会触发这一步（与 Kraken Mount 的做法相同）。拉起时 elfldr 若返回 `Error reading`（自拷贝不存在），页面显示提示；缓存到新版时 `updateready` 事件让页面自动刷新。首次使用需在 PS5 本机浏览器用 `127.0.0.1:8686` 打开一次页面，浏览器才会缓存它。
- 由系统的应用安装器注册它。**不得**链接 `libSceAppInstUtil`：一旦在链接中加入它的桩库，payload 在主机上根本无法启动。改为在运行时加载该模块（与采集所用的 `libSceAvcap2` 一样），并通过 `kernel_dynlib_dlsym` 按名称查找函数（`Initialize`、`Terminate`、`AppUnInstall`、`AppInstallAll`）；在固件 12.40 上，无论按名称还是按 payload 管理器使用的 NID，都找不到 `AppInstallTitleDir`，因此像 payload 管理器一样，用 `AppInstallAll` 注册 `/user/app` 中的新标题。
- 当文件本就正确且标记文件（`.registered`）表明安装器已接受它们时，不做任何操作；文件正确但从未注册过（此前安装器失败）的情况会重试。端口或图标不同时会重新安装。失败只记录日志，程序继续运行。
- `POST /api/uninstall-shortcut` 取消注册该条目（`sceAppInstUtilAppUnInstall`）并删除文件。

标题 id 是固定的；deeplink 中的端口（8686）也是服务器唯一会绑定的端口，因此条目不会与之失步。PC 端测试用一个行为与主机一致的假实现（没有 `AppInstallTitleDir`）检查文件和对安装器的调用。在主机上，安装器会接受该目录（日志为 `shortcut: the home screen entry opens ...`）。

## 16. 自启动副本、休眠恢复

- Makefile 采用两阶段构建：先编译不带自启动副本的 stage 1，去掉符号表后由 `tools/embed.py` 嵌入 stage 2。stage 2 启动时把这份字节写入 `/data/sono/sono.elf`（临时文件 + `fsync` + 原子改名；内容相同则跳过），日志为 `self-copy: saved ...`。因此每次发送新 ELF 都会同时更新图标所用的启动副本，无需第二次上传。
- 主机进入休眠时 payload 收到 `SIGSTOP`/`SIGCONT`，USB 总线会重新枚举；原有的 ugen 文件描述符虽然还在，但所有 HCI 控制传输都会返回 `errno=25 (ENOTTY)`。`UsbHciTransport` 把这类错误标记为 `broken()`；`Service::checkResumeSignal()` 也会设置重开标志。射频线程空闲时关闭控制器、按保存的 VID/PID 重新查找适配器（`/dev/ugenX.Y` 可能已变化）并打开，恢复自动回连。这样既不会在死控制器上空转寻呼，也覆盖了没有收到唤醒信号的情况。
