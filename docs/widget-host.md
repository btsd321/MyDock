# 小部件宿主契约（widget host）

> 本文是小部件宿主的接口契约：协议帧、数据模型、宿主与 dock 的职责边界。
> 实现对照本文与 `src/widgets/host/WidgetProtocol.hpp`、`src/widgets/host/WidgetTypes.hpp`；
> 本文与头文件不一致时以本文为准，并在同一提交里修正头文件。

## 1. 进程模型

| 项 | 约定 |
|---|---|
| 进程 | dock 是 `my_dock.exe`；小部件宿主是 `my_dock_widgets.exe`，与 dock 同目录。**全部小部件跑在这一个宿主进程里。** |
| 绘制 | 小部件窗口由宿主创建和绘制，dock 不参与。 |
| 管道内容 | 只传控制命令和状态。频谱、系统监控等高频数据只在宿主进程内部流动。 |
| 拉起 | dock 用 `QProcess` 拉起并监督宿主。宿主没有令牌（见 §2）时直接退出，用户双击 exe 不会启动。 |
| 退出 | 管道断开立即退出。宿主另持有 dock 的进程句柄（`OpenProcess(SYNCHRONIZE)`），dock 结束时宿主也结束，避免孤儿进程。dock 正常退出时先发 `host.shutdown`，2 秒内未退出就强制结束。 |
| 网络 | **只有宿主进程里的天气模块联网**（§8）。dock 主程序和其他小部件不含网络代码，由 `scripts/offline-check.ps1` 检查。 |
| 依赖方向 | 由 CMake 目标强制：`widgets_proto → core`、`widgets_host → widgets_proto + render + win`、`ui → docklayer + render + launcher + win + widgets_proto`。宿主复用 `render::SkinLoader`，按皮肤 id 自行加载皮肤。 |

## 2. 管道与安全

- 传输：`QLocalServer` / `QLocalSocket`（Windows 上即命名管道），用 qtbase 已有的 `network` 特性，不新增依赖。
- 角色：dock 是服务端，宿主是客户端。
- 管道名：`my_dock-widgets-<用户名>-<会话号>`，与单实例的命名方式一致。
- 访问控制：`QLocalServer::UserAccessOption`，只允许当前用户连接。
- 令牌：每次拉起前 dock 用 `QRandomGenerator::system()` 生成 128 位随机令牌，经环境变量 `MYDOCK_WIDGET_TOKEN` 传给宿主；宿主读取后立即从自身环境中删除。握手令牌不匹配即断开。威胁模型：防止同一用户的其他进程冒充宿主，不防同用户的调试器。

## 3. 帧格式与消息

**帧**：8 字节固定头 + UTF-8 紧凑 JSON 负载。

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 2 | `magic` | 固定 `'M'` `'D'`（0x4D 0x44）；不符即断开，让「读错位」一眼可见 |
| 2 | 1 | `ver` | 协议版本，必须等于 `kProtocolVersion`；不一致直接断开，不必先解 JSON |
| 3 | 1 | `flags` | 已定义位只有 bit0 = 负载 zlib 压缩；当前不压缩，发送方必须写 0，出现未定义位即断开 |
| 4 | 4 | `payloadLen` | 负载长度，小端 `uint32`；只计 JSON 负载，不含帧头 |
| 8 | `payloadLen` | `payload` | UTF-8 紧凑 JSON 信封 |

负载上限 1 MiB（整帧最大 1 MiB + 8 字节）。magic / 版本 / flags 不合法、超限、JSON 损坏或信封不合法时**直接断开**，由监督者按崩溃处理（不做重同步：断开后按 §4 退避重启宿主，比在字节流里找边界可靠得多）。

**信封**：

```json
{"v":1,"type":"request","id":7,"method":"widget.add","params":{"type":"clock"}}
{"v":1,"type":"response","id":7,"ok":true,"result":{"instanceId":"w-3f2a"}}
{"v":1,"type":"response","id":8,"ok":false,"error":{"code":"unknown_type","message":"..."}}
{"v":1,"type":"event","method":"widget.changed","params":{"instances":[]}}
```

- `id` 为请求方自增的正整数，响应原样带回；事件没有 `id`。
- 不认识的字段一律忽略；不认识的 method 返回错误码 `unknown_method`。
- `v` 不一致时 dock 记日志并结束宿主，不兼容旧版本。

**错误码**：`unknown_method`、`unknown_type`、`unknown_instance`、`invalid_params`、`internal`、`already_exists`（单实例类型已有存活实例）。

**握手**：宿主连上后第一帧必须是请求 `host.hello`，参数 `{protocol, token, hostVersion, pid, widgetTypes}`；dock 校验通过回 `ok:true`，否则断开并结束宿主。握手完成前收到其他帧也按失败处理。

**方法**：

| 方向 | method | 参数 | 说明 |
|---|---|---|---|
| dock → 宿主 | `widget.list` | — | 返回全部实例 |
| | `widget.add` | `{type}` | 新增实例，返回 `instanceId` |
| | `widget.remove` | `{instanceId}` | 删除实例及其数据文件 |
| | `widget.setVisible` | `{instanceId \| "*", visible}` | `*` 表示全部；Alt+W 由 dock 根据最近一次 `widget.changed` 取反后发送 |
| | `widget.configure` | `{instanceId, settings}` | 合并修改实例设置，返回归一化后的设置 |
| | `host.setSkin` | `{id, cornerRadius, opacity}` | dock 切换皮肤后转发 |
| | `host.ping` | — | 心跳 |
| | `host.shutdown` | — | 正常退出（宿主先落盘再回响应） |
| 宿主 → dock | `widget.changed` | `{instances}` | 增删、移动、改设置后推送全量实例列表 |
| | `widget.quarantined` | `{instanceId, reason}` | 实例被隔离（§4） |
| | `host.error` | `{message}` | 非致命错误，dock 只记日志 |

## 4. 监督策略

- **崩溃**：宿主异常退出后按 1、2、4、8、16 秒退避重启。10 分钟内崩溃超过 5 次停止重启，此后进入终态（重启 dock 才恢复）。
- **卡死**：dock 每 5 秒发 `host.ping`，3 秒内未响应记一次超时，连续 3 次即结束宿主并计入崩溃次数。
- **崩溃隔离**：宿主创建每个实例前，在 `widget-host-state.json` 写入「正在加载的 instanceId」，创建完成后清除。启动时若发现残留标记，跳过该实例并发 `widget.quarantined`。运行中途的崩溃无法归到具体实例，只消耗重启预算。被隔离的实例保留在 `widgets.json` 中，`quarantined: true`，用户可在菜单里重试或移除。
- dock 侧监督与管道读写都在 GUI 线程事件循环中异步进行，不阻塞绘制。

## 5. 持久化

- `widgets.json`：与 `dock.json` 同目录（`AppConfigLocation`），**只由宿主读写**，`QSaveFile` 原子写。dock 不读，只通过 `widget.list` / `widget.changed` 获取状态。

```json
{"version":1,"instances":[
  {"id":"w-3f2a","type":"clock","screen":"\\\\.\\DISPLAY1","pos":{"x":1600,"y":120},
   "scale":100,"locked":false,"visible":true,"quarantined":false,
   "settings":{"format24h":true,"showSeconds":false,"showDate":true}}
]}
```

- `scale` 取 50–200（步进 25），越界截断；缺字段用默认值；位置所在屏幕已断开时拉回主屏可见区。
- 待办与便签的正文较大，单独存放在 `widget-data/<instanceId>.json`（同目录，`QSaveFile`，编辑后 1 秒防抖写入），`widget.remove` 时一并删除。
- 天气缓存 `weather-cache.json`、定位缓存 `location-cache.json` 同目录，只由宿主读写。

## 6. 小部件窗口约定

- 无边框 `Qt::Tool` 窗口，透明背景，不进任务栏和 Alt+Tab。
- 层级置底：`HWND_BOTTOM`，激活后重新压回底层。**不挂 WorkerW 桌面层**；Win+D 隐藏后用 Alt+W 找回。
- 左键拖动移动；锁定后不可拖动且鼠标穿透（锁定后窗口收不到鼠标，只能从 dock 右键「小部件」菜单解除）。右键菜单只有「删除」；锁定与缩放档位没有界面入口，需要时手工改 `widgets.json`。
- 配色与圆角取自当前皮肤，收到 `host.setSkin` 后立即重绘。
- `paintEvent` 只查缓存和贴图，不做 IO、不分配大对象。帧计时用 `FrameTimingProbe`，日志分类 `mydock.widgets.paint`。

## 7. 内置小部件清单

每种内置小部件只有一款样式。

| type | 功能 | 数据来源 | 刷新 | settings（默认值） |
|---|---|---|---|---|
| `clock` | 数字时钟 + 日期 | `QDateTime` | 对齐整秒；不显示秒时对齐整分 | `format24h`(true)、`showSeconds`(false)、`showDate`(true) |
| `calendar` | 公历月历，今天高亮 | `QDate` | 跨零点 | `weekStartsMonday`(true) |
| `sysmon` | CPU、内存、磁盘、网络上下行 | `GetSystemTimes`、`GlobalMemoryStatusEx`、`GetDiskFreeSpaceExW`、`GetIfTable2` 差值 | 1 Hz | `showCpu/showMemory/showDisk/showNetwork`(true)、`disk`("C:") |
| `spectrum` | 系统音频频谱 | WASAPI loopback（默认输出设备），1024 点 FFT → 32 个对数频段 | 有声音 30 fps，静音 2 秒后停刷 | `bands` 16–64(32) |
| `battery` | 电量百分比、充电状态、剩余时间 | `GetSystemPowerStatus` | 30 秒；收到 `WM_POWERBROADCAST` 立即刷新 | `showTime`(true)。无电池时显示「已接通电源」 |
| `todo` | 待办列表：新增、勾选、删除 | `widget-data/<id>.json` | 编辑时 | 正文上限 200 条、每条 500 字符 |
| `notes` | 多行便签，自动保存 | `widget-data/<id>.json` | 编辑时 | 正文上限 64 KiB |
| `weather` | 当前天气 + 3 天预报 | Open-Meteo（§8） | 默认 30 分钟 | `location`("")、`refreshMinutes` 15–180(30) |

- 数学与解析（FFT、频段划分、天气 JSON 解析、设置归一化）放在 `src/widgets/`，不依赖 Win32，可直接单测；Win32 调用放在 `src/win/`。
- 输出设备变化时（`IMMNotificationClient`）重开 loopback；没有设备时频谱为空、不报错。

## 8. 天气与定位

**数据源**：[Open-Meteo](https://open-meteo.com/) 免费 API（预报 + 地理编码），无需 API key。条款（2026-11-20 核实）：

- 数据按 CC BY 4.0 授权，**显示数据的位置旁必须给出 "Weather data by Open-Meteo.com" 链接**；天气小部件底部固定显示该署名，点击用浏览器打开官网。
- 免费层仅限非商业使用，上限 10 000 次/天、5 000 次/小时、600 次/分钟。默认 30 分钟刷新、定位结果缓存 24 小时，远低于上限。
- 地名库来自 GeoNames（CC BY 4.0），一并在 `THIRD_PARTY_NOTICES.md` 登记。

**定位优先级**（从高到低）：

1. **手动地点**：`settings.location` 非空时直接使用，可以是城市名（经 Open-Meteo 地理编码换成经纬度）或 `"纬度,经度"`。
2. **IP 定位**：通过 `IpLocator` 接口查询公网 IP 的大致位置，结果缓存 24 小时。默认端点是 ipwho.is（免 key、HTTPS），端点可在构造 `HttpIpLocator::Config` 时替换。
3. **系统定位**：IP 定位失败时，弹窗说明用途并申请 Windows 定位权限（`Windows.Devices.Geolocation.Geolocator::RequestAccessAsync`）。用户拒绝，或系统「允许桌面应用访问你的位置」关闭时，记住选择（`locationConsent: "denied"`），之后不再弹窗；重新申请入口是点击天气小部件的「未知」图标（没有独立的小部件设置界面）。
4. 以上都失败：显示**未知天气图标**（`tabler/cloud-question.svg`）。

**失败显示**：断网、超时、接口错误或定位失败时，只显示未知天气图标，不显示上次缓存的数据。

**网络行为**：
- 请求只在用户添加了天气小部件后发出；移除最后一个天气实例后停止全部请求。
- `QNetworkAccessManager` 跟随系统代理；单次请求超时 10 秒；失败后按 1、2、4 分钟退避，之后回到正常刷新周期。
- `README.md` 说明天气会访问的域名（Open-Meteo 与 IP 定位服务）以及会发送的数据（公网 IP、经纬度或城市名）。

**天气状况映射**：Open-Meteo 的 WMO weather code 映射到 `sun`、`moon-stars`（夜间晴）、`cloud`、`cloud-rain`、`cloud-snow`、`cloud-storm`、`haze`（雾）这些已下载图标；未覆盖的代码一律显示 `cloud-question`。

## 9. 全局快捷键

用 `RegisterHotKey` 注册，存于 `dock.json` 的 `settings.hotkeys`（`QKeySequence::PortableText` 文本，空串表示禁用）。注册失败（被其他程序占用）时记日志，并在 Dock 设置的「快捷键」页标红。快捷键由 dock 处理，不经过宿主，宿主停止时 Alt+W 只提示「小部件宿主未运行」。

| 键 | 动作 | 默认值 |
|---|---|---|
| `toggleDock` | 显示/隐藏 dock | Alt+D |
| `launchPad` | 打开启动台 | Alt+Q |
| `toggleWidgets` | 显示/隐藏全部小部件 | Alt+W |
| `toggleDesktopIcons` | 显示/隐藏桌面图标 | Alt+I |
| `powerMenu` | 弹出电源菜单 | 不设 |
| `systemSettings` | 打开 Windows 设置 | 不设 |
| `openSettings` | 打开 Dock 设置窗口 | Alt+T |

- 默认键位只保留与功能一一对应的绑定：隐藏 dock 已有 Alt+D，不再绑定重复的 Alt+H；截图、取色、搜索 my_dock 没有对应功能，不做。
- Alt+D 在浏览器和资源管理器里是「定位地址栏」，全局注册后这些程序收不到，可改键或清空。
- 显示/隐藏桌面图标：经桌面视图 `IFolderView2` 读写 `FWF_NOICONS`（与右键「查看 → 显示桌面图标」同一标志），状态由资源管理器持久保存。dock 隐藏成功后在 `HKCU\Software\btsd321\my_dock` 写 `DesktopIconsHiddenByDock=1`（REG_DWORD），经 Alt+I 显示成功后删除；只有该标记存在时，dock 才在退出（关闭窗口、`aboutToQuit`、注销 / 关机）与下次启动（上次崩溃）时恢复显示，恢复失败保留标记下次再试。恢复前若图标已可见（用户自己从右键菜单显示过）只删标记。

## 10. 第三方接口（结构已定义，当前不加载）

形态参照 DSH 的插件机制（清单 + 版本兼容检查 + 上下文生命周期 + 坏插件可停用），但**不照搬它的进程内 Node 运行时**：第三方小部件是独立进程，只推送声明式视图模型，由宿主按当前皮肤绘制。

### 10.1 运行形态

- 第三方小部件是一个独立可执行程序（语言不限：Node、Python、C# 等均可），由宿主拉起。
- 与宿主之间复用 §3 的分帧 JSON 协议（独立管道、独立令牌，握手 method 为 `plugin.hello`）。
- 插件**不创建窗口、不绘制**，只推送视图模型（§10.4），宿主负责窗口、皮肤、拖动、锁定、缩放。
- 插件进程崩溃或卡死只影响它自己：宿主按 §4 同样的退避与预算策略单独监督每个插件进程，超过预算后标记为隔离，宿主和其他小部件继续运行。

### 10.2 清单 `widget.json`

参照 `package.json` 的写法，放在插件目录根部：

```json
{
  "name": "com.example.stocks",
  "version": "1.2.0",
  "engines": {"mydock": "^1"},
  "kind": "process",
  "main": "stocks.exe",
  "permissions": ["network"],
  "settings": [
    {"key": "symbol", "type": "string", "default": "AAPL"},
    {"key": "refreshMinutes", "type": "int", "min": 1, "max": 120, "default": 5}
  ],
  "meta": {
    "displayName": {"zh": "股票", "en": "Stocks"},
    "description": {"zh": "显示股价", "en": "Shows stock prices"},
    "icon": "icon.png"
  }
}
```

| 字段 | 必填 | 说明 |
|---|---|---|
| `name` | 是 | 反向域名形式的全局唯一 id，同时作为实例的 `type` |
| `version` | 是 | semver |
| `engines.mydock` | 是 | 兼容的宿主 API 版本范围（semver range），对应 `WidgetProtocol.hpp` 的 `kWidgetApiVersion` |
| `kind` | 是 | 当前只定义 `process`；`builtin` 保留给内置小部件，第三方不可使用 |
| `main` | 是 | 相对插件目录的入口可执行文件，不能跳出插件目录 |
| `permissions` | 否 | 能力声明，目前只有 `network`（宿主据此在设置界面提示用户；进程级网络无法由宿主拦截，这是声明而非沙盒） |
| `settings` | 否 | 字段表：`key`、`type`（`bool` / `int` / `string` / `enum`）、`min` / `max` / `options`、`default`；宿主按此生成设置界面并做归一化（越界截断、缺失补默认值） |
| `meta` | 否 | 显示元数据，按界面语言取值，缺失时退回 `name` |

### 10.3 兼容性与坏插件

- 启用前检查 `engines.mydock`：不满足时拒绝启用，并给出原因（例如「需要宿主 API ^2，当前为 1」）。
- 清单解析失败、入口不存在、握手失败、启动即崩溃的插件：**仍保留在列表里**，带上错误原因，可以停用、可以移除，**不能启用**。与 §4 的 `quarantined` 合并处理。
- 启停状态只记录与默认值不同的项（参照 DSH profile patch 的做法），保存在 `widgets.json` 的 `plugins` 字段。

### 10.4 `WidgetContext` 生命周期

参照 Cordis 的 `ctx`：每个小部件实例（内置或第三方）在创建时拿到一个 `WidgetContext`，通过它注册的一切由宿主在卸载时统一回收。

| 能力 | 内置小部件（C++） | 第三方插件（经协议） |
|---|---|---|
| 设置 | `ctx.settings()`，已归一化 | `plugin.hello` 响应里带上 settings，变更时推送 `plugin.settingsChanged` |
| 皮肤 | `ctx.skin()` + `skinChanged` 信号 | 不需要：宿主负责绘制 |
| 存储 | `ctx.storage()`，对应 `widget-data/<instanceId>.json`，上限 `kWidgetStorageMaxBytes`（512 KiB），`write()` 返回是否接受 | `storage.get` / `storage.set`，单实例上限 256 KiB |
| 定时器 | `ctx.setInterval()` / `ctx.setTimeout()` / `ctx.clearTimer()`，句柄由宿主分配 | 插件自管 |
| 日志 | `ctx.log()`，分类 `mydock.widgets.<type>` | `host.log` 方法，宿主加前缀后写日志 |
| 网络 | 需在注册信息里声明 `network`，才能拿到 `ctx.network()` | 由清单 `permissions` 声明 |
| 视图 | 自绘（`paintEvent`） | `view.update` 推送视图模型 |
| 卸载 | `WidgetWindow::onDispose()`；宿主回收定时器、存储句柄、网络请求 | 宿主发 `plugin.dispose`，3 秒内未退出则结束进程 |

**视图模型**（第三方插件推送，宿主绘制）：一个有限元素树，元素类型为 `text`、`icon`（只能引用插件目录内的图片或内置图标名）、`progress`、`list`、`button`、`row` / `column`（布局容器）。按钮点击由宿主回发 `view.action {id}`。单帧上限沿用 §3 的 1 MiB，推送频率由宿主限流到 ≤ 10 次/秒。

### 10.5 当前实现范围

- 8 个内置小部件按 §10.4 的 `WidgetContext` 接口编写，通过 `WidgetFactory` 以 `kind: "builtin"` 注册；这层就是将来开放第三方时的接口，宿主不需要再改。
- `WidgetProtocol.hpp` 定义 `kWidgetApiVersion = 1`；类型、设置与实例结构写在 `WidgetTypes.hpp`，`WidgetContext` / `WidgetStorage` / `WidgetFactory` 接口写在 `WidgetContext.hpp`。
- **不实现**：扫描第三方目录、加载第三方进程、视图模型绘制器、`plugin.*` / `storage.*` / `view.*` 方法。用户目录 `%LOCALAPPDATA%\my_dock\widgets\` 里出现清单时只忽略并记日志。