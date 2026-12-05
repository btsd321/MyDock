/**
 * @file   LaunchPadWindowBackground.cpp
 * @brief  启动台背景：来源解析、静态壁纸位图生成与动态背景（视频 / 场景）播放器接线。
 *
 * @details
 * 从 LaunchPadWindow.cpp 拆出：`reloadBackground()` 按设置解析来源，静态图片交给
 * `LaunchPadBackdrop` 生成位图，视频 / 场景交给 `wallpaper::BackdropPlayer`；
 * 帧轮询、播放参数下发与系统模糊兜底也在这里。
 *
 * @note 窗口不可见时不读盘、不出帧：由调用方在 hideEvent 里暂停播放器。
 */
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QScreen>
#include <QTimer>
#include <type_traits>
#include <utility>
#include <variant>

#include "launcher/LaunchPadModel.hpp"
#include "ui/launchpad/LaunchPadBackdrop.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "wallpaper/BackdropPlayer.hpp"
#include "wallpaper/BackdropResolver.hpp"
#include "wallpaper/WallpaperTypes.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

namespace my_dock::ui
{
namespace
{
QString backdropSourceKey(const wallpaper::WallpaperDescriptor& descriptor)
{
    QString key = std::visit(
        [](const auto& source) -> QString
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, wallpaper::ImageSource>)
            {
                return QStringLiteral("image|") + source.path;
            }
            else if constexpr (std::is_same_v<Source, wallpaper::VideoSource>)
            {
                return QStringLiteral("video|") + source.path;
            }
            else
            {
                return QStringLiteral("scene|") + source.projectDir + QLatin1Char('|') +
                       source.pkgPath;
            }
        },
        descriptor.source);
    key += QLatin1Char('|');
    key += descriptor.monitorKey;
    return key;
}

/**
 * @brief 取静态图片来源的路径。
 * @param descriptor 壁纸描述。
 * @return 图片路径；不是图片来源时为空。
 */
QString staticImagePath(const wallpaper::WallpaperDescriptor& descriptor)
{
    if (const auto* image = std::get_if<wallpaper::ImageSource>(&descriptor.source))
    {
        return image->path;
    }
    return {};
}

/**
 * @brief 把界面层的背景来源映射成解析器偏好。
 * @param source 启动台设置里的来源。
 * @return 对应的解析偏好；纯色不参与壁纸解析，按系统壁纸处理。
 */
wallpaper::BackdropPreference backdropPreference(launcher::LaunchPadBackgroundSource source)
{
    switch (source)
    {
        case launcher::LaunchPadBackgroundSource::WallpaperEngine:
            return wallpaper::BackdropPreference::WallpaperEngine;
        case launcher::LaunchPadBackgroundSource::CustomImage:
            return wallpaper::BackdropPreference::CustomImage;
        case launcher::LaunchPadBackgroundSource::SolidColor:
        case launcher::LaunchPadBackgroundSource::SystemWallpaper:
        default:
            return wallpaper::BackdropPreference::SystemWallpaper;
    }
}
}  // namespace

void LaunchPadWindow::reloadBackground()
{
    // 来源由设置显式给出：纯色直接画，其余交给 wallpaper::resolveBackdrop；
    // 静态图片仍由 LaunchPadBackdrop 生成位图（缓存键、模糊、失败重试规则不变），
    // 视频 / 场景交给播放器，首帧到达前画深色渐变
    const launcher::LaunchPadSettings& current = settings();
    const qint32 blur = qBound<qint32>(launcher::kMinBackgroundBlur, current.backgroundBlur,
                                       launcher::kMaxBackgroundBlur);

    if (current.backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor)
    {
        // 纯色不读盘、不解码：停掉动态播放器并清掉静态位图，避免旧背景叠在纯色上
        stopDynamicBackdrop();
        m_failedDynamicKey.clear();
        refreshStaticBackdrop(QString(), blur);
        m_solidBackdrop = QColor(current.backgroundColor);
        if (!m_solidBackdrop.isValid())
        {
            m_solidBackdrop = QColor(launcher::defaultBackgroundColor());
        }
        applyWindowBlurBackdrop();
        update();
        return;
    }

    m_solidBackdrop = QColor();
    wallpaper::BackdropRequest request;
    request.preference = backdropPreference(current.backgroundSource);
    request.customPath = current.backgroundPath;
    request.monitorIndex = backdropMonitorIndex();
    QString diagnostics;
    const std::optional<wallpaper::WallpaperDescriptor> descriptor =
        wallpaper::resolveBackdrop(request, m_backdropProbes, &diagnostics);
    qCDebug(lcLaunchpad).noquote() << "backdrop resolve:" << diagnostics;

    if (!descriptor.has_value())
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    if (wallpaper::isStaticImageSource(descriptor->source))
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(staticImagePath(*descriptor), blur);
        return;
    }

    const QString key = backdropSourceKey(*descriptor);
    if (key != m_failedDynamicKey && startDynamicBackdrop(*descriptor, key, blur))
    {
        // 动态背景工作中：不保留静态位图，首帧到达前按「没有背景」画深色渐变
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    // 动态来源不可用（没有创建函数、启动失败或之前播放失败过）：回退到系统壁纸
    m_failedDynamicKey = key;
    stopDynamicBackdrop();
    refreshStaticBackdrop(
        m_backdropProbes.systemWallpaperPath ? m_backdropProbes.systemWallpaperPath() : QString(),
        blur);
}

void LaunchPadWindow::refreshStaticBackdrop(const QString& path, qint32 blur)
{
    LaunchPadBackdropRequest request;
    request.path = path;
    request.logicalSize = size();
    request.devicePixelRatio = devicePixelRatioF();
    request.blur = blur;
#if defined(MYDOCK_TESTING)
    // 用例据此断言「设置变化后背景确实重绘」：只有真的走了生成路径才计数
    if (m_backdrop.refresh(request))
    {
        ++m_backgroundReloadCount;
    }
#else
    m_backdrop.refresh(request);
#endif
}

bool LaunchPadWindow::startDynamicBackdrop(const wallpaper::WallpaperDescriptor& descriptor,
                                           const QString& key, qint32 blur)
{
    const wallpaper::PlaybackSpec spec = backdropSpec(blur);
    if (m_player != nullptr && m_playerKey == key)
    {
        // 同一来源：只下发新的尺寸 / 模糊 / 帧率，播放器自己判断要不要重建共享内存
        m_player->updateSpec(spec);
        return !m_player->hasFailed(nullptr);
    }
    stopDynamicBackdrop();
    if (!m_playerFactory)
    {
        return false;
    }
    m_player = m_playerFactory(descriptor);
    if (m_player == nullptr)
    {
        return false;
    }
    QString error;
    if (!m_player->start(spec, &error))
    {
        qCWarning(lcLaunchpad).noquote() << "dynamic backdrop start failed:" << error;
        m_player.reset();
        return false;
    }
    m_playerKey = key;
    if (isVisible())
    {
        m_framePollTimer.start();
    }
    qCInfo(lcLaunchpad).noquote() << "dynamic backdrop started:" << key;
    return true;
}

void LaunchPadWindow::stopDynamicBackdrop()
{
    m_framePollTimer.stop();
    m_player.reset();
    m_playerKey.clear();
    m_backdropFrame = QImage();
}

void LaunchPadWindow::pollBackdropFrame()
{
    if (m_player == nullptr)
    {
        m_framePollTimer.stop();
        return;
    }
    QString error;
    if (m_player->hasFailed(&error))
    {
        // 播放中失败（辅助进程放弃、解码 / 渲染致命错误）：同一来源不再重试，回退到系统壁纸
        qCWarning(lcLaunchpad).noquote() << "dynamic backdrop failed:" << error;
        m_failedDynamicKey = m_playerKey;
        stopDynamicBackdrop();
        refreshStaticBackdrop(
            m_backdropProbes.systemWallpaperPath ? m_backdropProbes.systemWallpaperPath()
                                                 : QString(),
            qBound<qint32>(launcher::kMinBackgroundBlur, settings().backgroundBlur,
                           launcher::kMaxBackgroundBlur));
        applyWindowBlurBackdrop();
        update();
        return;
    }
    // 入场动画期间只接收第一帧：整屏换帧会和逐列滑入争同一帧的绘制时间
    if (m_slidePhase == SlidePhase::Opening && !m_backdropFrame.isNull())
    {
        return;
    }
    std::optional<QImage> frame = m_player->takeFrame();
    if (!frame.has_value())
    {
        return;
    }
    const bool first = m_backdropFrame.isNull();
    m_backdropFrame = std::move(*frame);
    if (first)
    {
        // 有了可用帧：系统模糊兜底不再需要
        applyWindowBlurBackdrop();
    }
    update();
}

wallpaper::PlaybackSpec LaunchPadWindow::backdropSpec(qint32 blur) const
{
    wallpaper::PlaybackSpec spec;
    spec.logicalSize = size();
    spec.devicePixelRatio = devicePixelRatioF();
    spec.blur = blur;
    spec.maxFps = m_backdropMaxFps;
    // 壁纸音轨：静态来源（系统壁纸 / 纯色 / 指定图片）本来就没有音轨，宿主会忽略这两个字段
    spec.audioEnabled = settings().backgroundAudioEnabled;
    spec.audioVolume = settings().backgroundAudioVolume;
    return spec;
}

qint32 LaunchPadWindow::backdropMonitorIndex() const
{
    // Qt 在 Windows 上保留每块屏幕左上角的原生坐标（尺寸按像素比缩放），
    // 左上角点必然落在该显示器的 rcMonitor 里，可以直接交给按物理像素查找的 monitorIndexAt
    const QScreen* current = screen();
    if (current == nullptr)
    {
        return 0;
    }
    return win::monitorIndexAt(current->geometry().topLeft());
}

void LaunchPadWindow::scheduleBackgroundRefresh()
{
    // 去抖：每次请求都重启同一个单次定时器。滑杆连续拖动会连发几十次 settingsEdited，
    // 只有最后一次（松手前的最终值）会真正解码壁纸，不会排队几十次全屏解码
    m_backgroundRefreshTimer.start();
}

void LaunchPadWindow::applyWindowBlurBackdrop()
{
    // 壁纸拿不到（无壁纸或路径失效）且用户要求模糊时用系统模糊兜底；纯色背景不需要模糊，
    // 其余情况明确关闭，避免上一次打开时开启的强调策略残留。失败（系统不支持 / 无头平台）
    // 只记调试日志
    // 「没有可用背景帧」= 动态背景还没出首帧且没有静态位图与纯色
    const bool solid =
        settings().backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor;
    const bool wantBlur =
        !solid && m_backdropFrame.isNull() && m_backdrop.isNull() && settings().backgroundBlur > 0;
    if (!win::setWindowBlurBehind(static_cast<quintptr>(winId()), wantBlur) && wantBlur)
    {
        qCDebug(lcLaunchpad) << "window blur unavailable, using solid backdrop";
    }
}

}  // namespace my_dock::ui
