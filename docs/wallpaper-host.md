# 壁纸辅助进程契约（wallpaper host）

> 本文是 dock（`my_dock.exe`）与壁纸辅助进程（`my_dock_wallpaper.exe`）之间的业务契约：
> 进程边界、方法表、共享内存帧缓冲与回退规则。通用的管道、握手、心跳、监督与帧格式见
> [ipc.md](ipc.md)。本文与头文件不一致时以本文为准，并在同一提交里修正头文件。

## 1. 进程边界

| 进程 | 链接 | 职责 |
|---|---|---|
| `my_dock.exe` | `my_dock_wallpaper_client` + `my_dock_ipc`（只有 Qt） | 来源判定、静态图片解码、创建共享内存、读帧绘制 |
| `my_dock_wallpaper.exe` | client + source + format + media + scene（FFmpeg、volk / VMA / glslang） | 视频解码、场景渲染、写共享内存 |

- FFmpeg / Vulkan / glslang **只**链接进辅助进程。驱动、解码器或创意工坊内容导致的崩溃
  只带走辅助进程，dock 回退到下一级来源。
- 静态图片（自定义背景、系统壁纸、Wallpaper Engine 图片型壁纸）留在 dock 进程里解码，
  不经过辅助进程。
- 辅助进程是 WIN32 程序，不建窗口，没有令牌环境变量时直接退出（用户双击无效果）。

## 2. 启动与身份

| 项 | 值（`src/wallpaper/WallpaperProtocol.hpp`） |
|---|---|
| 程序 | dock 同目录的 `my_dock_wallpaper.exe` |
| 管道 | `ipc::sessionScopedPipeName("my_dock-wallpaper")` |
| 令牌变量 | `MYDOCK_WALLPAPER_TOKEN`（子进程读后立即从环境删除） |
| 协议版本 | `kWallpaperProtocolVersion = 1` |
| 握手 / 心跳 / 关闭 | `host.hello` / `host.ping` / `host.shutdown` |

- **懒启动**：`LaunchPadController` 第一次需要视频 / 场景背景时才创建
  `WallpaperHostSupervisor` 并拉起进程；只用静态背景的用户永远不会启动它。
- **关闭**：`DockWindow::closeEvent` 调 `LaunchPadController::shutdownWallpaperHost()`
  发 `host.shutdown`（立即返回，超时由 `ipc::ProcessSupervisor` kill）。
- 辅助进程监视父进程，dock 异常退出时自行退出。
- 重启、退避与崩溃预算沿用 ipc.md §6；进入 `GaveUp` 后不再拉起，当前播放器判定失败。
- `host.hello` 参数额外带 `hostVersion` 与 `backends`（可尝试的出帧后端键）。

## 3. 方法表

dock → 辅助进程（请求，立即回响应，实际结果由事件给出）：

| 方法 | 参数 | 结果 |
|---|---|---|
| `wallpaper.open` | `descriptor`、`spec`、`surface` | `{animated}`：按来源种类的预期值，以首帧事件为准 |
| `wallpaper.updateSpec` | `spec`、`surface` | `{}` |
| `wallpaper.pause` | 无 | `{}`：停止出帧与播放时钟 |
| `wallpaper.resume` | 无 | `{}` |
| `wallpaper.close` | 无 | `{}`：释放解码器 / 渲染器 / 写端 |

辅助进程 → dock（事件）：

| 事件 | 参数 | 含义 |
|---|---|---|
| `wallpaper.firstFrame` | `animated`（bool）、`backend`（`video` / `vulkan` / `opengl`） | 第一帧已发布到共享内存 |
| `wallpaper.error` | `code`、`message`、`fatal`（bool，缺省按 true） | 出错；`fatal` 时来源已关闭 |

- 参数按 `WallpaperProtocol` 的 `encode/decode*` 编解码，双方都按不可信输入校验；
  `surface.frameSize` 必须等于 `backdropFrameSize(spec)`，否则回 `invalid_params`。
- 事件里的字符串字段 dock 侧截断到 512 字符。
- 错误码：`source_unavailable`、`decode_failed`、`backend_unavailable`、`unsupported`、
  `surface_invalid`。

## 4. 共享内存帧缓冲

布局与发布协议见 `src/ipc/SharedFrameLayout.hpp`（ipc.md §7），这里只写壁纸侧的约定：

- **dock 创建、辅助进程打开**。映射名 `Local\my_dock-wallpaper-fb-<128 位随机十六进制>`，
  每次创建都新生成，只经已握手的管道随 `surface` 下发；安全描述符
  `D:P(A;;GA;;;<当前用户 SID>)`，同名映射已存在时拒绝创建。
- 帧尺寸 `backdropFrameSize(spec)`：物理尺寸除以模糊倍数（1..16，线性）后向上取整，
  上限 `kSharedFrameMaxPixels = 7680 × 4320`（与 `wallpaper::kMaxBackdropFramePixels`
  相等，由 `tst_sharedframebuffer` 静态断言）。模糊靠「降采样出帧 + 绘制时平滑放大」实现。
- 像素 BGRA8 预乘（`QImage::Format_ARGB32_Premultiplied`），stride = 宽 × 4。
- **重建**：帧尺寸变化（窗口尺寸、像素比、模糊）时 dock 新建映射、generation 加一，随
  `wallpaper.updateSpec` 下发；只改帧率时不重建。辅助进程重启后 dock 换一块新映射重新
  `wallpaper.open`。
- 读者校验 magic / 版本 / generation / 尺寸 / stride，任一不符视为「没有新帧」。

## 5. 出帧

- 出帧在辅助进程的 `QThread` 工作线程里（`FrameProducer`），定时器间隔 `1000 / maxFps`。
- **视频**：`VideoDecoder` 循环播放，按墙钟取帧：每拍把解码推进到当前播放时间，只发布
  最后一帧；每拍最多解 8 帧，落后超过 1 s 直接对齐当前时间。
- **场景**：先找作者内嵌的 MP4（项目里最大的 `.tex`，`TexFile::isVideoMp4`），写到
  `<CacheLocation>/wallpaper-video/`（内容哈希命名，最多保留 4 个），按视频播放；
  没有内嵌视频才用 `SceneRenderer`。`isAnimated()` 为 false（没有 GIF 图层）时只渲染
  一帧。渲染失败（设备丢失）时重建渲染器，最多 3 次，之后报 `backend_unavailable`。
- 暂停时停定时器与播放时钟；`updateSpec` 后补出一帧，暂停中或静态场景也能拿到新尺寸。

## 6. 回退规则

来源判定（`wallpaper::resolveBackdrop`）按启动台设置里的显式偏好执行：

- `system`：只解析系统壁纸；
- `wallpaperEngine`：Wallpaper Engine 当前显示器的壁纸（显示器序号由
  `win::monitorIndexAt()` 取启动台所在屏幕）→ 系统壁纸；
- `image`：自定义图片 → Wallpaper Engine 当前壁纸 → 系统壁纸；
- `solid`：不进入 wallpaper 模块，由启动台窗口直接画纯色。

任何一级失败都记 diagnostics 并落到下一级；全都没有时画深色渐变。

启动台（`LaunchPadWindow`）：

1. 静态图片走 `LaunchPadBackdrop`，缓存键、模糊、去抖与失败重试规则不变。
2. 视频 / 场景创建远程播放器；首帧到达前画深色渐变，不阻塞打开动画。
3. 入场动画期间只显示第一帧，动画结束后按帧率连续更新；帧率 = min(绘制帧率, 30)。
4. 隐藏时 `pause` 并停止轮询，显示时 `resume`。
5. 播放器失败（`GaveUp`、致命 `wallpaper.error`、`wallpaper.open` 被拒、程序缺失）时回退到
   系统壁纸静态图；同一来源键在窗口生命周期内不再重试。超时与断开不算失败（等重启）。
6. 系统模糊兜底（`applyWindowBlurBackdrop`）只在「没有可用背景帧 / 位图」且来源不是纯色、模糊 > 0 时开启。
7. 背景不透明度设置对动态帧与纯色同样生效。

## 7. 测试

| 用例 | 覆盖 |
|---|---|
| `tst_sharedframebuffer` | 读写往返、只取最新、多线程不撕裂、头部篡改、尺寸 / 代号 / 名字冲突、上限、重建 |
| `tst_backdropplayer` | 工厂分派、静态播放器出一帧与失败、远程播放器的懒启动 / 重开 / 失败路径（假链路，不拉起进程） |
| `tst_launchpaddynamicbackdrop` | 启动台接入：注入探测函数与假播放器，首帧前渐变、入场只取首帧、暂停恢复、失败回退 |

用例不拉起真实辅助进程、不读本机 Wallpaper Engine（测试目标默认清空 WE 安装目录探测）。

## 8. 需要真机验证的事项与已知限制

- 真实 `my_dock_wallpaper.exe` 播放视频 / 场景的端到端链路没有自动化用例，需在装有
  Wallpaper Engine 的机器上手工确认：视频壁纸、带内嵌 MP4 的场景、纯场景各一个。
- 多显示器下启动台所在屏幕与 WE 显示器键（`Monitor0` …）的对应关系依赖
  `monitorIndexAt()` 的枚举顺序，需在多屏机器上核对。
- 场景渲染器执行图层上的 effect 链（`effects/*/effect.json` 的材质 pass、FBO 与纹理绑定），
  但粒子、文字、光源、音频、全屏后处理层、puppet 与 SceneScript 仍不执行，画面与 WE 本体
  不完全一致；单个 effect 规划或编译失败时只跳过该 effect。
- 内嵌视频缓存不随卸载清理（位于用户缓存目录）。
- 静态图片在启动台里仍由 `LaunchPadBackdrop` 生成，`StaticImagePlayer` 目前只供工厂与用例使用。
