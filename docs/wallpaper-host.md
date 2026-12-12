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
| `wallpaper.frameReady` | `sequence`（帧序号，与共享内存头一致） | 又发布了一帧；dock 收到即取帧重绘 |
| `wallpaper.error` | `code`、`message`、`fatal`（bool，缺省按 true） | 出错；`fatal` 时来源已关闭 |

- 参数按 `WallpaperProtocol` 的 `encode/decode*` 编解码，双方都按不可信输入校验；
  `surface.frameSize` 必须等于 `backdropFrameSize(spec)`，否则回 `invalid_params`。
- `spec` 的壁纸音轨字段：`audio`（bool，缺省 false）与 `volume`（0–100，缺省 70，越界钳制）。
  旧 dock 发来的 spec 没有这两个字段，宿主按「不出声」处理；非布尔 / 非数值仍是 `invalid_params`。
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

- 出帧在辅助进程的 `QThread` 工作线程里（`FrameProducer`），标称间隔 `1000 / maxFps`。
  定时器是**单次触发**：每拍结束后由 `PublishPacer`（纯逻辑，带单测）按**绝对截止时刻**排下一拍，
  只等「截止时刻 − 现在」，因此单拍内的解码/回读耗时会被下一次等待吸收，发布间隔不随负载漂移
  （实测：重复触发的定时器发布间隔在 32~61 ms 之间抖动）；落后超过一整拍（卡顿、休眠唤醒）时
  重新对齐，不连发补拍。
- 每次发布成功都会向 dock 发 `wallpaper.frameReady`（见 §3 事件表）：dock 收到就取帧，
  不按固定周期轮询共享内存。
- 发布间隔优先取**显示器刷新率的整数分之一**：`spec.displayRefreshHz` 由 dock 填（`QScreen`
  查询），帧率由 `wallpaper::BackdropFrameRate` 选成「不超过上限、且能整除刷新率」的值
  （120Hz→30、60Hz→30、144Hz→24…）。`PublishPacer` 因此按 33333µs（4 个刷新周期）而不是
  33ms 排拍 —— 按标称毫秒整数排会让每帧在 vsync 网格上以约 0.8ms/帧的速度漂移。
- **呈现方式**由 `spec.presentMode` 选择：`pixels`（默认）把帧回读到共享内存交给 dock 绘制；
  `window` 由辅助进程把帧写进共享纹理环，dock 用 DirectComposition 在启动台窗口内合成，
  不回读、也不上传整屏位图。字段可缺省，未知字符串按 `pixels` 处理，类型不符算协议错误。
- 环里的纹理尺寸是**降采样后的帧尺寸**（`backdropFrameSize()`），交换链用
  `DXGI_SCALING_STRETCH` 拉伸到窗口，因此 GPU 只处理小纹理，模糊观感与「降采样出帧 +
  GUI 平滑放大」等价。呈现节拍由 dock 侧的 `CompositionTicker` 按目标帧率驱动。
- **铺满窗口**的裁切由 `wallpaper::coverSourceRect()` 计算（等比覆盖 + 居中裁切）：`window`
  模式下它的结果直接作为视频处理器 `VideoProcessorBlt` 的源矩形，目标矩形是整个窗口。
- **呈现**由 dock 侧 `ui/launchpad/CompositionTicker` 驱动：独立线程阻塞 `DwmFlush()`，
  每 N 次真实合成（N = 刷新率/帧率）通知 GUI 线程重绘一次，`frameReady` 只更新「最新帧」；
  这样每个画面都能拿到完整的 N 个刷新周期上屏。拿不到合成节拍（远程会话、合成被禁用）时
  自动退回「收到新帧就重绘 + 250ms 兜底轮询」。
- **视频**：`VideoDecoder` 循环播放，按墙钟取帧。每拍先用 `advance()` 把解码推进到当前
  播放时间（只解码，4K60 实测约 0.24 ms/帧），**只对跨过墙钟点的那一帧**做缩放与回读，
  因此每拍的回读次数恒为 1；60fps 素材在 30fps 输出下要跨两帧，被跨过的那帧不再付出
  回读代价。每拍最多推进 8 帧，落后超过 1 s 直接对齐当前时间（丢帧但不慢放）。
  这套节奏决策在 `media/VideoPacing`（纯逻辑，带单测）。
- **场景**：先找作者内嵌的 MP4（项目里最大的 `.tex`，`TexFile::isVideoMp4`），写到
  `<CacheLocation>/wallpaper-video/`（内容哈希命名，最多保留 4 个），按视频播放；
  没有内嵌视频才用 `SceneRenderer`。`isAnimated()` 为 false（GIF 图层、随 `g_Time` 变化的
  effect、puppet 骨骼动画都没有）时只渲染一帧。渲染失败（设备丢失）时重建渲染器，最多 3 次，
  之后报 `backend_unavailable`。
- **puppet 骨骼动画**：模型 json 里的 `puppet` 指向 `models/*_puppet.mdl`（MDLV / MDLS / MDLA），
  解析成顶点、索引、骨骼与动画后按网格绘制，顶点在着色器里按四骨加权蒙皮；
  `animationlayers` 逐层叠加（`blend` 覆盖、`additive` 叠加相对 rest 的变化），
  每帧的骨骼矩阵由 `scene/PuppetAnimator` 在 CPU 侧算出（rest 逆缓存、按模型复用）再上传。
  不支持的模型版本、骨骼数超过着色器容量（64）、网格上传失败、或图层同时挂了 effect 时，
  退回静态贴图并各记一条带对象 id 的告警。
- **粒子**：`particle` 对象按 `particles/presets/*.json` 加载 preset（发射器 / 初始化器 /
  算子 / 渲染器），材质给出雪碧图纹理，帧数取纹理旁的 `<纹理>.tex-json` 的
  `spritesheetsequences[0].frames`。模拟在 CPU：按 `rate` 生成、`lifetimerandom` 寿命、
  `movement` 重力与阻尼、`alphafade` 淡入淡出、`turbulentvelocityrandom` 湍流；
  `angularmovement` 让角速度推进旋转、施加 `force` 角加速度、按 `drag` 让角速度指数衰减。
  固定种子可复现，`starttime` 预热让打开时空中已有粒子。
  对象上的 `instanceoverride`（`count` / `rate` / `lifetime` / `size` / `speed` / `alpha`）按官方
  `IParticleSystemInstance` 的语义当倍率用：分别乘粒子数上限、发射率、寿命、尺寸、初速度与图层
  透明度，缺省 1.0 等于不改。其中 `speed` 作用于所有速度类初值：线速度、角速度与初转角都乘它。
  渲染口径对齐 WE 自带的粒子着色器（WE 安装目录 `assets/shaders/common_particles.h`、
  `genericparticle.vert` / `.geom`）：粒子四边形**宽 = size、高 = size × 单帧高/宽**。
  粒子的旋转是三维的：`rotationrandom` / `angularvelocityrandom` 的三个分量分别对应绕
  X / Y / Z 轴，贴片的两个基向量由 `Rz(z) · Rx(x) · Ry(y)` 合成（与 WE 的
  `ComputeParticleTangents()` 同构），因此绕 X 或 Y 倾斜时四边形的宽或高按 cos 收缩，
  表现为花瓣在空间里翻面。
  `sizerandom` 的值是四边形宽度的两倍，所以宽度 = 值 × `instanceoverride.size` / 2
  （与 linux-wallpaperengine 的 `createSizeRandomInitializer` 一致，也和 WE 实拍逐处比对的
  花瓣宽度吻合）；单帧尺寸取纹理旁 `.tex-json` 的 `spritesheetsequences[0]`，其中
  `width` / `height` 是**单帧**像素尺寸而不是整图尺寸（例：`rosepetals` 单帧 102.5x128、整图
  512x128；`leaves1` 单帧 85.33x102.4、整图 512x512 排成 6 列 x 5 行）。图集按
  `纹理尺寸 / 单帧尺寸` 得到行列数，帧号行优先取 uv 子矩形，因此多行图集也能取对帧；
  缺 `.tex-json` 时按 1 帧、整张纹理贴到四边形上。帧号按 `animationmode` 决定：
  `randomframe`（WE 文档：Random frame）在出生时取一个随机帧并**整段寿命固定不变**；
  `sequence` 按 `floor(frac(年龄 / 寿命) × 帧数 × sequencemultiplier) % 帧数` 播放，
  即整段动画在寿命里循环若干次。
  `movement` 算子没写 `gravity` 时按 WE 的默认零重力处理（只有显式给了重力才施加加速度）。
  粒子按「场景时间 → 整数步数」推进（每步 1/60 秒），逐帧推进与时间回退重放走同一串步，
  所以同一毫秒的渲染结果逐像素一致。
  每帧把粒子展开成四边形（位置 / 雪碧图 uv / 顶点色）写进预分配的顶点缓冲，用
  `particleProgram` 按材质混合模式绘制。只支持 `sprite` 渲染器；未知的发射器 / 初始化器 /
  算子逐条告警并按已实现部分绘制，粒子数超过模拟上限（2048）只画前 N 个并告警，
  非 sprite 渲染器整层跳过。
- 暂停时停定时器与播放时钟；`updateSpec` 后补出一帧，暂停中或静态场景也能拿到新尺寸。

### 5.1 解码与缩放（硬解优先）

视频壁纸要处理「4K 源 → 2K 窗口」的帧，解码与缩放都在辅助进程里完成：

- **硬解优先**：`VideoDecoder::Options::preferHardware` 默认 true，先建 D3D11VA 设备
  （`av_hwdevice_ctx_create`）；设备创建失败、解码器没有 d3d11va 配置、或该格式解不了时
  静默回退软解。
- **GPU 缩放**：硬解帧是 GPU 纹理（`AV_PIX_FMT_D3D11`），交给 `media/D3d11FrameScaler`
  用 `ID3D11VideoProcessor` 按「等比铺满 + 居中裁切」缩放到 `backdropFrameSize(spec)` 并转成
  BGRA，再 `CopyResource` 到 staging 纹理回读——只有目标尺寸的像素过内存总线，CPU 不做
  4K 缩放。设备、`ID3D11VideoDevice` 与 `ID3D11VideoContext` 都取自 FFmpeg 的
  `AVD3D11VADeviceContext`，不另建 D3D11 设备。
- **回退**：设备创建失败、驱动不支持该输入格式、输入视图或 `VideoProcessorBlt` 失败、
  以及 FFmpeg 在 `get_format` 里自行退回软解，都改走软解；`pull()` 按帧的真实像素格式判断，
  不会把软解帧当硬解帧。硬解中途缩放失败时重开一次软解解码器。
- **软解线程数**：`softwareDecodeThreads(源尺寸)` 按分辨率与逻辑核数给：4K 及以上取
  `min(核数/2, 8)`（至少 4），1080p 及以上取 `min(核数/4, 4)`（至少 2），更小的源固定 2。
- **非阻塞回读**：staging 纹理是双缓冲——本拍把缩放结果 `CopyResource` 进一块并 `Flush()`，
  同时用 `D3D11_MAP_FLAG_DO_NOT_WAIT` 试读上一拍提交的那一块；还没拷完就放弃这一帧
  （`ScalerStatus::Pending`），绝不在这里阻塞。原因：阻塞式 `Map()` 会让「一拍慢」变成
  「拍拍都慢」——实测启动台整屏出画约 10 秒后 `Map()` 从 11 ms 涨到 64~80 ms，
  发布的帧率被一起拖到 8.7~10/s；改成非阻塞后同一场景连续 30 秒稳定在 30.3/s、零丢帧。
  拷贝后的 `Flush()` 不能省：`DO_NOT_WAIT` 版 `Map` 不会替你把命令提交给 GPU，
  不刷的话拷贝一直留在驱动队列里，每一拍都读到「还在画」，帧会被全部丢掉。
- 实测（Ryzen 9 8945HX + RTX 5070 Laptop，3840×2160 60fps H.264，输出 2560×1440）：
  硬解 + GPU 缩放 8.1 ms/帧；软解（8 线程）+ swscale 17.9 ms/帧；改动前的 2 线程软解
  24~26 ms/帧。回读仍是这条路径最贵的单项，因此每拍**只能回读一次**（见 §5 的取帧节奏）。
- 回读目标与 dock 侧读帧都从进程内定长块池（`ipc::FrameBufferPool`，Boost.Pool）取像素缓冲：
  同一尺寸反复复用同一块内存，避免每帧几十 MB 的分配 / 释放。池只消除分配与缺页成本，
  不减少内存拷贝；空闲块上限 2 块/尺寸，超过上限整档归还系统。
- 硬解纹理只能带 `D3D11_BIND_DECODER`（叠加 `RENDER_TARGET` 会让 `CreateTexture2D`
  以 `E_INVALIDARG` 失败）；视频处理器的输入视图直接接受解码器纹理。
- 色彩：按 `AVFrame::colorspace` / `color_range` 设置视频处理器的输入色彩空间，输出全范围
  BGRA；系数选择与 swscale 路径一致（BT.601 系、以及未标注且不足 720 行用 601，其余用 709），
  BT.2020 由软件色彩空间接口表达不了，按 709 处理（见 §8）。输出 alpha 不是 255 的驱动会在
  首帧探测到并补成不透明。
- 源尺寸取帧的可见尺寸（`frame->width/height` 减去 `crop_*`），不是纹理尺寸：硬解纹理按
  coded / 对齐尺寸分配（1080p 常见 1920×1088），用纹理尺寸会把填充行一起缩放；源矩形同时
  加上 `crop_left` / `crop_top` 偏移。

### 5.2 壁纸音轨

启动台可以给视频壁纸播放它自带的音轨（默认关闭，见启动台设置里的「壁纸声音」）。

- 位置：音轨与视频同进程（`my_dock_wallpaper.exe`），由 `wallpaperhost/AudioChannel` 负责：
  `media/AudioDecoder`（FFmpeg 解音轨 + `swresample` 重采样成 float32 交织）→
  `win::AudioRender`（WASAPI 共享模式输出到默认渲染设备）。
- 格式对齐：先打开渲染设备拿设备混音格式（采样率 / 声道），再按它打开解码器，两端天然一致；
  设备混音格式是 16 / 32 位整数时由渲染端在写入时转换，解码器始终输出 float32。
- 生命周期跟随 `spec`：`wallpaper.open` / `updateSpec` 里的 `audio` 与 `volume` 决定开关与音量，
  `wallpaper.pause` / `resume` 同时暂停与恢复出声，`wallpaper.close` 停线程并释放设备。
- 循环：解码器到结尾先冲干重采样器的滤波延迟，再 seek 回 0（第一段 3ms 淡入）；音视频各自
  按自身时长循环，不做采样级对齐——壁纸环境音不需要，当前也没有主时钟。
- 设备变化：渲染端读写出 `AUDCLNT_E_DEVICE_INVALIDATED` 时结束自身线程，`AudioChannel` 按 1 秒
  退避重建设备与解码器（重开会让音轨回到开头，属可接受降级），连续失败 3 次后放弃。
- 降级：文件没有音轨、没有音频设备（沙盒 / 远程会话）、解码失败、设备被独占，全部只记日志并
  让 `AudioChannel::isActive()` 为 false，**出帧与回退链路完全不受影响**。
- 范围：只对视频来源（含场景里作者内嵌的 MP4）生效；纯场景（web / 着色器类）没有音轨。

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
3. 取帧由宿主事件驱动：辅助进程每发布一帧发 `wallpaper.frameReady`，dock 收到就取帧并重绘；
   250ms 兜底轮询只在事件丢失时补取。**不按绘制帧率轮询共享内存** —— 生产端与消费端各自
   定周期会让两个定时器的相位碰撞，实测表现为同一帧在屏上停 66ms（每秒约 2 次）。
4. 入场动画期间只显示第一帧，动画结束后连续更新；出帧帧率上限 = min(绘制帧率, 30)，随
   `spec.maxFps` 下发给宿主。
5. 隐藏时 `pause` 并停止兜底轮询，显示时 `resume`。
6. 播放器失败（`GaveUp`、致命 `wallpaper.error`、`wallpaper.open` 被拒、程序缺失）时回退到
   系统壁纸静态图；同一来源键在窗口生命周期内不再重试。超时与断开不算失败（等重启）。
7. 系统模糊兜底（`applyWindowBlurBackdrop`）只在「没有可用背景帧 / 位图」且来源不是纯色、模糊 > 0 时开启。
8. 背景不透明度设置对动态帧与纯色同样生效。

## 7. 测试

| 用例 | 覆盖 |
|---|---|
| `tst_sharedframebuffer` | 读写往返、只取最新、多线程不撕裂、头部篡改、尺寸 / 代号 / 名字冲突、上限、重建 |
| `tst_backdropplayer` | 工厂分派、静态播放器出一帧与失败、远程播放器的懒启动 / 重开 / 失败路径（假链路，不拉起进程） |
| `tst_launchpaddynamicbackdrop` | 启动台接入：注入探测函数与假播放器，首帧前渐变、入场只取首帧、暂停恢复、失败回退、声音设置随 spec 下发 |
| `tst_audiodecoder` | 合成 WAV 解码：float32 交织输出、重采样比例、循环与 `rewind()`、空音轨不死循环 |
| `tst_audiochannel` | 音轨通道：无文件 / 非音频文件降级、有设备时的启停与音量暂停、重复 start 换音轨 |
| `tst_audiorender` | 混音格式判定、无设备降级、启动 / 推样本 / 停止幂等、音量越界夹取 |
| `tst_videodecoder` | 打开校验、cover 裁切、输出格式 / 不透明度、时间戳与循环、硬解回退、软解线程数按分辨率封顶；真实样本用例（需 `MYDOCK_WE_SAMPLE_VIDEO`）比对「硬解 + GPU 缩放」与软解逐像素一致，并打印两档尺寸的每帧耗时 |

用例不拉起真实辅助进程、不读本机 Wallpaper Engine（测试目标默认清空 WE 安装目录探测）。
GPU 缩放需要 D3D11 视频处理器：没有可用设备时用例自动走软解分支，不跳过也不失败。

## 8. 需要真机验证的事项与已知限制

- 真实 `my_dock_wallpaper.exe` 播放视频 / 场景的端到端链路没有自动化用例，需在装有
  Wallpaper Engine 的机器上手工确认：视频壁纸、带内嵌 MP4 的场景、纯场景各一个。
- 多显示器下启动台所在屏幕与 WE 显示器键（`Monitor0` …）的对应关系依赖
  `monitorIndexAt()` 的枚举顺序，需在多屏机器上核对。
- 场景渲染器执行图层上的 effect 链（`effects/*/effect.json` 的材质 pass、FBO 与纹理绑定），
  但文字、光源、音频、全屏后处理层与 SceneScript 仍不执行，画面与 WE 本体不完全一致；
  单个 effect 规划或编译失败时只跳过该 effect。
- WE **内置** effect（`shake` / `waterwaves` / `waterripple` / `clouds` 这类）的着色器与材质默认值
  不在壁纸包里，而是从 WE 安装目录的 `assets/`（`weAssetsDir`，即
  `assets/effects/<名字>/shaders/effects/<名字>.frag`）解析；装了 WE 的机器上通常都能取到。
  取不到（没装 WE、`weAssetsDir` 为空或 assets 不完整）时该 effect 记一条「着色器缺失」并跳过，
  图层退化为静态贴图。
- 内嵌视频缓存不随卸载清理（位于用户缓存目录）。
- 静态图片在启动台里仍由 `LaunchPadBackdrop` 生成，`StaticImagePlayer` 目前只供工厂与用例使用。
- 视频硬解与 GPU 缩放依赖 D3D11 视频处理器：远程会话、虚拟显示驱动或很老的 GPU 上可能创建
  失败，此时整条链路回退软解（大分辨率会更吃 CPU，画面与色彩不受影响）。
- 10-bit / HDR 源不做色调映射：视频处理器与 swscale 都直接转到 8 位 BGRA，HDR 素材看起来
  会比播放器偏灰；BT.2020 素材按 BT.709 系数转换（`YCbCr_Matrix` 只有 601/709 两档），
  高饱和区域颜色会略有偏差，与引入硬解之前的行为一致。

### 窗口呈现的数据流（`presentMode = window`）

1. `VideoDecoder::advance()` 解码出一帧（硬解纹理留在 GPU 上）；
2. `FrameProducer::produceToWindow()`：`ID3D11VideoProcessor` 把这一帧缩放到
   `backdropFrameSize()` 并写进 `BackdropTextureRing` 的当前可写纹理 —— **不经过 staging、
   不经过 CPU**，写完推进可读下标；
3. 通知 dock 新帧可读（`wallpaper.frameTexture`），dock 侧 `CompositionTicker` 按
   30/60fps 排拍（`spec.displayRefreshHz` 决定「几个刷新周期一帧」），把该纹理 `Present`
   进自己的 composition swapchain；
4. 宿主不再向共享内存发布帧，dock 也不需要为背景帧重绘 Qt 内容 —— 视频由 DWM 在 GPU 合成。

不可用时的回退：软解（没有可共用的 D3D11 设备）、环创建或代理打开失败 → 把
`spec.presentMode` 改回 `pixels`，本拍继续按像素路径发布，画面不会变黑。

### 共享纹理环（`presentMode = window` 的宿主产出）

独立背景窗口在 Windows 上不可行：窗口被启动台完全遮挡时会被判为 occluded，DWM 停止消费其帧，
`Present` 最终阻塞（实测 1~2 秒后卡死、无崩溃）。因此视频帧改为**共享纹理**交付，由启动台窗口
自己合成：

- `wallpaperhost::BackdropTextureRing`：2~3 张 `D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
  SHARED_KEYEDMUTEX` 的 BGRA 纹理（尺寸为 `backdropFrameSize()` 的降采样尺寸）；
- 每拍：`VideoDecoder::takePendingInto(环纹理)` → `ID3D11VideoProcessor` 缩放到该纹理 →
  `advance()` 推进可读下标（全程不经过 CPU）；
- drop 侧（`wallpaper.textureHandles`）请求一次环的句柄与尺寸，之后靠 `wallpaper.frameTexture`
  事件里的环下标取最新一帧；
- 下标轮换由纯函数 `wallpaper::nextRingIndex()` 决定（有单测）。

对端在 `AcquireSync` 失败（宿主正在写）时跳过该帧，绝不阻塞出帧线程。

### dock 侧合成（`presentMode = window` 的消费者）

启动台是**一个透明窗口、两层 visual**：窗口由平台插件 `windowsdcomp`（overlay port
`overlay_ports/mydock-qwindows-dcomp`，源码是官方 qtbase 6.11.2 加 `patches/windowsdcomp.patch`）
用 DirectComposition 承载，visual 树为 `root → [背景 visual（视频）, UI visual（Qt 内容）]`。

- 窗口样式：透明 + 无边框的顶层窗口在 `CreateWindowEx` 时就带上 `WS_EX_NOREDIRECTIONBITMAP`，
  不再用 `WS_EX_LAYERED` / `UpdateLayeredWindow`；Qt 的 backing store 位图按 dirty 区域逐行拷进
  DYNAMIC 纹理，再经 composition swapchain 以**预乘 alpha** 呈现，所以窗口能做真透明
- 视频层：`BackdropCompositor` 通过 native resource（`dcompvideovisual` / `dcompdevice` /
  `dcompcompositiondevice`）拿到插件的背景 visual，用同一台 D3D11 设备把共享纹理环
  `CopyResource` 进自己的 composition swapchain 后 `Present`；帧下标来自
  `wallpaper.frameTexture`，句柄换代时整环重建
- 层序：背景 visual 插在 UI visual 之下，所以图标、搜索框、滚动条永远盖在视频上；两者由 DWM
  在 GPU 合成，不经过 CPU
- 不透明度：设置里的背景不透明度映射到 `IDCompositionEffectGroup::SetOpacity`（整层 alpha）——
  0% 完全透出桌面，100% 是完整视频；像素路径仍由 QPainter 按同一设置绘制
- 回退：拿不到 DComp 资源（非 Windows / 未以 `-platform windowsdcomp` 启动）时启动台走像素路径，
  行为与旧版本一致
