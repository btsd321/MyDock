/**
 * @file   WallpaperTypes.hpp
 * @brief  壁纸描述符与播放参数：dock、壁纸辅助进程与各层实现共用的值类型。
 *
 * @details
 * - `WallpaperSource` 是三种来源的 `std::variant`：静态图片、视频、Wallpaper Engine 场景。
 *   消费方用 `std::visit` 分派；多数分支按类型精确匹配，`FrameProducer::openSource()` 与
 *   启动台计算身份键的地方留了兜底 `else`，新增来源类型时要逐个检查这些兜底分支；
 * - `WallpaperDescriptor` 再带上来源出处（自定义 / Wallpaper Engine / 系统）与显示器键，
 *   出处只用于日志与回退决策，不影响解码；
 * - `PlaybackSpec` 描述输出帧：逻辑尺寸、像素比、模糊强度、帧率上限、显示器刷新率
 *   `displayRefreshHz`（性能提示，0 表示未知）、背景帧呈现方式 `presentMode`
 *   （`pixels` 回读给 dock 绘制、`window` 由辅助进程在自己的窗口里直接呈现）、渲染后端偏好、
 *   壁纸音轨的开关与音量。实际帧像素尺寸统一由 `backdropFrameSize()` 推导，dock 分配共享内存
 *   与辅助进程渲染用同一个函数，两边不会各算一份。
 *
 * @note
 * - 全部是可拷贝的值类型，只依赖 QtCore；线上编解码见 `WallpaperProtocol.hpp`。
 * - 模糊用「按降采样尺寸出帧、GUI 侧平滑放大」实现：强度越高帧越小，与
 *   `win::renderWallpaper()` 的降采样倍数口径一致（强度 100 对应 1/16）。
 */
#pragma once

#include <QSize>
#include <QString>
#include <QtGlobal>
#include <QtMath>
#include <cmath>
#include <variant>

#include "wallpaper/RenderBackend.hpp"

namespace my_dock::wallpaper
{
/// 动态背景默认帧率上限：不超过启动台绘制帧率，也避免与入场动画抢 GPU。
inline constexpr qint32 kDefaultBackdropMaxFps = 30;

/// 动态背景允许的最高帧率。
inline constexpr qint32 kMaxBackdropFps = 120;

/// 模糊强度上限，与 `launcher::kMaxBackgroundBlur` 一致。
inline constexpr qint32 kMaxBackdropBlur = 100;

/// 壁纸音轨的默认音量（百分比）：开启声音后不至于一上来就太响。
inline constexpr qint32 kDefaultBackdropAudioVolume = 70;

/// 壁纸音轨音量上限（百分比）。
inline constexpr qint32 kMaxBackdropAudioVolume = 100;

/// 模糊强度 100 时的降采样倍数，与 `win::renderWallpaper()` 的 kMaxBlurFactor 一致。
inline constexpr qreal kMaxBackdropBlurFactor = 16.0;

/// 显示器刷新率上限（Hz）：超过就按「未知」处理，用于拒绝不可信/异常输入。
inline constexpr qreal kMaxDisplayRefreshHz = 1000.0;

/// 单帧允许的最大像素数（8K）：超出即拒绝，防止配置或线上数据把共享内存撑爆。
inline constexpr qint64 kMaxBackdropFramePixels = qint64{7680} * qint64{4320};

/**
 * @brief 静态图片来源（自定义背景、系统壁纸，或 Wallpaper Engine 的图片型壁纸）。
 */
struct ImageSource
{
    QString path;  ///< 图片绝对路径
};

/**
 * @brief 视频来源（Wallpaper Engine 的 video 壁纸，或场景里作者内嵌的 MP4 已解出的文件）。
 */
struct VideoSource
{
    QString path;  ///< 视频绝对路径
};

/**
 * @brief Wallpaper Engine 场景来源。
 */
struct SceneSource
{
    QString projectDir;   ///< 创意工坊项目目录（含 project.json）
    QString pkgPath;      ///< scene.pkg 绝对路径；松散目录形式的场景为空
    QString weAssetsDir;  ///< WE 安装目录下的 assets/（内置 shader / effect / 材质），可能为空
};

/// 壁纸来源：三选一，消费方用 `std::visit` 分派。
using WallpaperSource = std::variant<ImageSource, VideoSource, SceneSource>;

/**
 * @brief 壁纸出处：决定失败时往哪一级回退。
 */
enum class WallpaperOrigin : qint32
{
    Custom = 0,           ///< 用户在启动台设置里指定的背景
    WallpaperEngine = 1,  ///< Wallpaper Engine 当前壁纸
    System = 2            ///< 系统桌面壁纸（SPI_GETDESKWALLPAPER）
};

/**
 * @brief 一张壁纸的完整描述。
 */
struct WallpaperDescriptor
{
    WallpaperSource source{ImageSource{}};            ///< 来源
    WallpaperOrigin origin{WallpaperOrigin::System};  ///< 出处
    QString monitorKey;  ///< WE 的显示器键（`Monitor0` 等）；非 WE 来源为空
};

/**
 * @brief 背景帧的呈现方式。
 */
enum class BackdropPresentMode : quint8
{
    Pixels = 0,  ///< 回读到共享内存，由 dock 绘制（默认；不依赖 D3D11 呈现）
    Window = 1   ///< 辅助进程在自己的背景窗口里直接呈现，不回读
};

/**
 * @brief 取呈现方式的显示 / 日志名。
 * @param mode 呈现方式。
 * @return `pixels` 或 `window`。
 */
inline const char* backdropPresentModeName(BackdropPresentMode mode)
{
    return mode == BackdropPresentMode::Window ? "window" : "pixels";
}

/**
 * @brief 把线上取值的呈现方式名解析回枚举。
 * @param name 线上取值；空字符串表示缺省。
 * @return 已知取值（`window` / `pixels`）返回对应枚举；缺省或未知取值返回 `Pixels`。
 */
inline BackdropPresentMode backdropPresentModeFromName(const QString& name)
{
    return name == QStringLiteral("window") ? BackdropPresentMode::Window
                                            : BackdropPresentMode::Pixels;
}

/**
 * @brief 输出帧的播放参数。
 */
struct PlaybackSpec
{
    QSize logicalSize;                      ///< 目标逻辑尺寸（启动台窗口客户区）
    qreal devicePixelRatio{1.0};            ///< 目标屏幕像素比
    qint32 blur{0};                         ///< 模糊强度 0..100，越界钳制
    qint32 maxFps{kDefaultBackdropMaxFps};  ///< 帧率上限，钳制到 1..kMaxBackdropFps
    qreal displayRefreshHz{0.0};  ///< 显示器刷新率（Hz）；0 表示未知，宿主退回按 maxFps 排拍
    BackdropPresentMode presentMode{BackdropPresentMode::Pixels};    ///< 背景帧呈现方式
    RenderBackendPreference backend{RenderBackendPreference::Auto};  ///< 场景渲染后端偏好
    bool audioEnabled{false};                         ///< 是否播放壁纸自带的音轨（默认关）
    qint32 audioVolume{kDefaultBackdropAudioVolume};  ///< 音轨音量 0..100，越界钳制
};

/**
 * @brief 判断来源是不是静态图片（静态图片留在 dock 进程里解码，不走辅助进程）。
 * @param source 壁纸来源。
 * @return `ImageSource` 返回 true。
 */
inline bool isStaticImageSource(const WallpaperSource& source)
{
    return std::holds_alternative<ImageSource>(source);
}

/**
 * @brief 按播放参数推导实际输出帧的像素尺寸。
 * @param spec 播放参数。
 * @return 物理像素尺寸除以模糊降采样倍数（至少 1×1）；参数无效或超过
 *         `kMaxBackdropFramePixels` 时返回空尺寸。
 * @note dock 分配共享内存与辅助进程出帧都必须调用本函数，不得各自换算。
 * @note 窗口呈现方式（帧以共享纹理交给 dock 的 GPU 层按 1:1 铺满屏幕）不降采样：
 *       降采样是为像素路径准备的（模糊本身会掩盖放大损失），用到 1:1 显示上就只是糊。
 */
inline QSize backdropFrameSize(const PlaybackSpec& spec)
{
    if (spec.logicalSize.isEmpty() || !(spec.devicePixelRatio > 0.0))
    {
        return {};
    }
    const qreal physicalWidth =
        static_cast<qreal>(spec.logicalSize.width()) * spec.devicePixelRatio;
    const qreal physicalHeight =
        static_cast<qreal>(spec.logicalSize.height()) * spec.devicePixelRatio;
    const qint32 blur = spec.presentMode == BackdropPresentMode::Window
                            ? 0
                            : qBound<qint32>(0, spec.blur, kMaxBackdropBlur);
    // 与 win::renderWallpaper 相同的线性插值：强度 0 不降采样，强度 100 降到 1/16
    const qreal factor = 1.0 + (static_cast<qreal>(blur) / static_cast<qreal>(kMaxBackdropBlur)) *
                                   (kMaxBackdropBlurFactor - 1.0);
    // `qCeil()` 返回 int：先按 qint32 上限钳制，避免超大或非有限值转成 int 的未定义行为
    const auto toEdge = [](qreal value) -> qint32
    {
        if (!std::isfinite(value))
        {
            return 1;
        }
        const qreal rounded = std::ceil(value);
        return qMax<qint32>(1, static_cast<qint32>(qMin<qreal>(rounded, 2147483647.0)));
    };
    const qint32 width = toEdge(physicalWidth / factor);
    const qint32 height = toEdge(physicalHeight / factor);
    if (qint64{width} * qint64{height} > kMaxBackdropFramePixels)
    {
        return {};
    }
    return QSize(width, height);
}

/**
 * @brief 把帧率上限钳制到允许范围。
 * @param fps 请求的帧率。
 * @return 1..kMaxBackdropFps 之间的值。
 */
inline qint32 clampBackdropFps(qint32 fps)
{
    return qBound<qint32>(1, fps, kMaxBackdropFps);
}
}  // namespace my_dock::wallpaper
