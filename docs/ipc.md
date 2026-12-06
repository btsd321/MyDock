# 进程间通信契约（ipc）

> 本文是 dock（`my_dock.exe`）与各辅助进程（小部件宿主 `my_dock_widgets.exe`、壁纸宿主
> `my_dock_wallpaper.exe`）共用的通信契约，实现在 `src/ipc/`（目标 `my_dock_ipc`，命名空间
> `my_dock::ipc`）。各业务的方法表、业务错误码与参数见各自文档，例如
> [widget-host.md](widget-host.md)。
> 本文与头文件不一致时以本文为准，并在同一提交里修正头文件。

## 1. 角色与组件

| 组件 | 所在进程 | 职责 |
|---|---|---|
| `ProcessSupervisor` | dock（父进程） | 拉起子进程、生成令牌、监听管道、握手校验、心跳、退避重启、正常关闭 |
| `ProtocolChannel` | dock（父进程） | 一条连接上的分帧、握手、请求表与超时、心跳、事件分发；只发信号，不碰进程 |
| `ChildConnection` | 子进程 | 读令牌、连管道、发握手、按方法名分发请求、推事件、父进程监视 |
| `FrameCodec` | 两端 | 帧编解码（§3） |
| `RestartPolicy` | dock | 退避档位与崩溃预算（§6） |
| `sessionScopedPipeName()` | 两端 | 管道名（§2） |

- 通用库只依赖 QtCore + QtNetwork（共享帧缓冲的接口另用到 QtGui 的 `QImage`），不认识任何业务类型。
- 方法名、协议版本、令牌环境变量名、握手参数、用户可见文本都由业务层传入。
- 全部收发在 GUI 线程事件循环中异步完成，不阻塞绘制。

## 2. 管道、令牌与访问控制

- 传输：`QLocalServer` / `QLocalSocket`（Windows 上即命名管道）。dock 是服务端，子进程是客户端，同一时刻只接受一条连接。
- 管道名：`<前缀>-<用户名>-<会话号>`，由 `sessionScopedPipeName(prefix)` 计算，两端各算一次必须得到同一字符串：
  - 用户名取环境变量 `USERNAME`；缺失时退回 `USERPROFILE` 目录名，最后退回 `user`；
  - 会话号取 `ProcessIdToSessionId`；失败时退回 `WTSGetActiveConsoleSessionId`，最后退回 `0`。
- 访问控制：`QLocalServer::UserAccessOption`，只允许当前用户连接。
- 令牌：每次拉起前 dock 用 `QRandomGenerator::system()` 生成随机令牌（默认 128 位，32 个十六进制字符），写入业务指定的环境变量传给子进程；子进程读取后立即 `qunsetenv()`。没有令牌的子进程直接退出（用户双击 exe 不会启动）。握手令牌不匹配即断开。威胁模型：防止同一用户的其他进程冒充子进程，不防同用户的调试器。

各业务的取值：

| 业务 | 管道名前缀 | 令牌环境变量 |
|---|---|---|
| 小部件宿主 | `my_dock-widgets` | `MYDOCK_WIDGET_TOKEN` |
| 壁纸宿主 | `my_dock-wallpaper` | `MYDOCK_WALLPAPER_TOKEN` |

## 3. 帧格式

8 字节固定头 + UTF-8 紧凑 JSON 负载。

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 2 | `magic` | 固定 `'M'` `'D'`（0x4D 0x44）；不符即断开 |
| 2 | 1 | `ver` | 协议版本，等于业务给定的版本号，与信封 `v` 相同；不一致直接断开 |
| 3 | 1 | `flags` | 已定义位只有 bit0 = 负载 zlib 压缩；当前不压缩，发送方必须写 0，出现任何非零位即断开 |
| 4 | 4 | `payloadLen` | 负载长度，小端 `uint32`；只计 JSON 负载，不含帧头 |
| 8 | `payloadLen` | `payload` | UTF-8 紧凑 JSON 信封 |

- 负载上限由业务给定，默认 1 MiB（`kDefaultMaxPayloadBytes`）。
- 长度为 0、magic / 版本 / flags 不合法、超限、JSON 损坏或信封不合法时**直接断开**，不做重同步；父进程把它当作一次崩溃处理（§6）。
- 解码数据不足时不消费缓冲区；粘包时一次只解一帧。

## 4. 信封与消息

```json
{"v":1,"type":"request","id":7,"method":"widget.add","params":{"type":"clock"}}
{"v":1,"type":"response","id":7,"ok":true,"result":{"instanceId":"w-3f2a"}}
{"v":1,"type":"response","id":8,"ok":false,"error":{"code":"unknown_type","message":"..."}}
{"v":1,"type":"event","method":"widget.changed","params":{"instances":[]}}
```

- `v`：协议版本，必须是数字且等于约定值。
- `type`：`request` / `response` / `event`。
- `id`：请求方自增的正整数（不超过 `qint32` 上限，不能是小数），响应原样带回；事件**不得**带 `id`。
- `method`：请求与事件必填，非空字符串；不认识的方法保留原文，由接收方回 `unknown_method`。
- `params`：可省略（视为 `{}`）；出现时必须是对象，`null` 也算类型错误。
- 响应必须有 bool 类型的 `ok`；成功时 `result` 可为任意 JSON（缺省为 `null`）；失败时 `error.code` 必须是字符串，`error.message` 只进日志。
- 业务声明了错误码表时，不在表里的 `error.code` 按 `internal` 接受，不因此断开。
- 不认识的其他字段一律忽略。

**通用错误码**（`IpcMessage.hpp`）：`unknown_method`、`invalid_params`、`internal`。业务错误码由各业务追加，线上同样是字符串。

**父进程本地的失败原因**（只出现在 `requestFailed` 信号里，不上线）：`not_ready`（未握手）、`timeout`（请求超时）、`disconnected`（连接断开时仍在途）、`io`（写管道失败）。

## 5. 握手、请求、事件与心跳

- **握手**：子进程连上后第一帧必须是业务指定的握手请求（小部件为 `host.hello`），参数至少含 `protocol`（协议版本）、`token`、`pid`，其余是业务参数。父进程校验通过回 `{"ok":true}` 的成功响应，否则断开并结束子进程。握手完成前收到其他帧同样按协议错误处理。
- **握手超时**：父子两端默认都是 15 秒（`kDefaultHandshakeTimeoutMs`）。父进程超时即结束
  子进程并计入崩溃；子进程超时即退出。留这么长是为了冷启动：辅助进程要加载 Qt + FFmpeg 等
  几十 MB 的 DLL，本机实测冷启动 2.8 秒，原来的 3 秒会把正常冷启动误判成超时并杀掉重启。
- **请求**：握手后只有父进程发请求；子进程发来请求即协议错误。每条请求默认 5 秒超时，超时既上报失败，也按子进程卡死结束它。
- **子进程分发**：心跳方法直接回空响应；关闭方法先调落盘回调、再回响应、然后退出；其他父→子方法交给业务处理器；不认识的方法回 `unknown_method`；子→父方向的方法被当作请求发来即断开。
- **事件**：只有子进程发；父进程只接受业务登记的事件方法，父→子方向的方法被当作事件发来即协议错误，其他不认识的事件只记日志。
- **心跳**：父进程默认每 5 秒发一次心跳请求，3 秒内未响应记一次超时，连续 3 次即结束子进程并计入崩溃。心跳不走请求表。

## 6. 监督与重启

状态机：

```
Stopped --start()--> Starting --握手通过--> Ready
Starting/Ready --失败且预算未耗尽--> Restarting --退避到期--> Starting
Starting/Ready --失败且预算耗尽----> GaveUp（终态）
Stopped/Restarting --监听失败或程序缺失--> GaveUp（不记崩溃、不查预算）
Starting/Ready --shutdown() 后进程退出--> Stopped
```

- 失败包括：进程异常退出、启动失败、握手失败或超时、协议错误、请求超时、心跳丢失、子进程主动断开管道。一次失败只记一次崩溃、只排一次重启。
- 退避：1、1、2、4、8、16 秒，之后保持 16 秒（首次失败与第二次失败都等待 `backoffBaseMs`）。
- 崩溃预算：10 分钟窗口内崩溃**超过** 5 次（第 6 次）即进入 `GaveUp`。这是终态，恢复只能重建监督者（即重启 dock）。
- 正常关闭：父进程发关闭方法，默认 2 秒内未退出就强制结束；关闭期间不重启，也不计崩溃。
- 孤儿防护：子进程在管道断开时立即退出；另持有父进程句柄（`OpenProcess(SYNCHRONIZE)` + `QWinEventNotifier`），父进程结束时自己也退出。父进程析构时若子进程仍在运行，强制结束并有上限地等待。
- 子进程的 stdout / stderr 按行转发到父进程日志。

## 7. 共享内存帧缓冲

高频像素数据（壁纸帧）不走管道，走共享内存帧缓冲，布局与发布协议见
`src/ipc/SharedFrameLayout.hpp`，读写端接口见 `src/ipc/SharedFrameBuffer.hpp`：

- 一块文件映射 = 4 KiB 头 + 3 个等长帧槽（三缓冲），像素格式 BGRA8 预乘；
- 单写者（辅助进程）、单读者（dock），用无锁的原子发布协议（写者发布槽号，读者登记槽号后
  复核未被写者占用再拷贝），不加锁、不撕裂；具体时序与内存序见 `SharedFrameLayout.hpp` 的文件头；
- 头里的 magic / 版本 / 代号 / 尺寸 / stride 对读者都是不可信输入，任一不符即视为「没有新帧」；
- 映射名由 dock 生成（含随机令牌），安全描述符只允许当前用户。

壁纸业务的方法表、映射名格式、重建规则与回退规则见 [wallpaper-host.md](wallpaper-host.md)。
