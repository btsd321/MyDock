/**
 * @file   LaunchPadWindowBackdrop.cpp
 * @brief   LaunchPad 的背景接入：呈现方式、窗口背景挂载与模糊铺底。
 *
 * @note 与 `LaunchPadWindow.cpp` 同属窗口实现，按子职责分文件；窗口状态仍由 LaunchPadWindow 持有。
 */
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QScreen>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "core/DockSettings.hpp"
#include "launcher/LaunchPadGrid.hpp"
#include "launcher/LaunchPadLayout.hpp"
#include "launcher/LaunchPadSlide.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindow_p.hpp"
#include "ui/launchpad/PlatformNativeBridge.hpp"
#include "ui/launchpad/detail/WindowPresentation.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

namespace my_dock::ui
{
using detail::windowPresentationEnabled;

bool LaunchPadWindow::usesWindowPresentation() const
{
    // 呈现方式是进程级常量：读一次环境变量即可。paintEvent 每帧都会问，不能在热路径上读环境
    static const bool enabled = windowPresentationEnabled();
    return enabled;
}

void LaunchPadWindow::retryAttachWindowBackdrop()
{
    constexpr qint32 kMaxAttachAttempts = 20;
    if (d->m_backdropAttachAttempts >= kMaxAttachAttempts)
    {
        qCWarning(lcLaunchpad) << "windowsdcomp visual unavailable, backdrop stays on pixels";
        return;
    }
    ++d->m_backdropAttachAttempts;
    QTimer::singleShot(50, this,
                       [this]()
                       {
                           attachWindowBackdrop();
                       });
}

void LaunchPadWindow::prewarm()
{
    // dock 启动时就做掉首次打开要付的初始化成本：建原生窗口、算版面、重建索引并预热图标、
    // 绑定 DComp 背景层。窗口全程不显示，也不启动出帧（帧留到真正打开时再开始）
    (void)winId();
    updateScreenGeometry();
    updateLayout();
    refresh();
    // 只有窗口呈现方式才需要背景层：像素路径与没有 DComp visual 的平台取不到 visual，
    // 在这里绑定只会白白排一串短延迟重试
    if (usesWindowPresentation())
    {
        attachWindowBackdrop();
    }
    // 壁纸宿主同样要在这里预热：创建播放器、打开场景（含粒子 starttime 的逐帧预模拟）要几百
    // 毫秒，留到第一次打开会全部顶在首帧前面。这里按当前屏幕尺寸起一次，随后立刻暂停出帧：
    // 场景与共享纹理留在宿主里，真正打开时只下发一次 spec。
    QElapsedTimer backdropTimer;
    backdropTimer.start();
    d->m_backdropPresenter.reload();
    d->m_backdropPresenter.pausePlayback();
    qCInfo(lcLaunchpad) << "launchpad prewarmed:" << backdropTimer.elapsed() << "ms";
}

bool LaunchPadWindow::attachWindowBackdrop()
{
    // 视频层由平台插件（windowsdcomp）在自己的 visual 树里提供：root → [背景 visual, UI visual]。
    // 这里取出背景 visual 与它的两台设备，交给合成器挂共享纹理交换链。
    // 窗口可能还没真正创建（winId 会强制创建），插件的 DComp visual 也要等窗口建好之后才存在：
    // 取不到就短延迟重试有限次，而不是永久退回像素路径
    (void)winId();
    QWindow* handle = windowHandle();
    if (handle == nullptr)
    {
        retryAttachWindowBackdrop();
        return false;
    }
    void* visual = platformWindowResource(handle, "dcompvideovisual");
    void* device = platformWindowResource(handle, "dcompdevice");
    void* composition = platformWindowResource(handle, "dcompcompositiondevice");
    if (visual == nullptr || device == nullptr || composition == nullptr)
    {
        retryAttachWindowBackdrop();
        return false;
    }
    d->m_backdropAttachAttempts = 0;
    // 每次调用都重新绑定：插件每次 createBackgroundVisual() 都会新建一个 visual 并挂在
    // UI visual 之下，因此不存在「同一个 visual 重复绑定」，指针每次都不一样。
    // 重绑时 attachToVisual() 会用最近一次交付的共享纹理句柄重开，画面不会停在旧 visual 上
    const bool ok = d->m_backdropPresenter.attachCompositor(visual, device, composition);
    // 绑定成功才让宿主按共享纹理环交付（spec 的 Window 呈现方式）：失败时宿主继续交像素帧，
    // paintContent 仍能把视频画出来，背景不会是空的
    d->m_backdropPresenter.setPreferWindowPresentation(ok);
    qCInfo(lcLaunchpad) << "window backdrop attached" << ok;
    applyBackdropOpacity();
    return ok;
}

void LaunchPadWindow::applyWindowBlurBackdrop()
{
    // 壁纸拿不到（无壁纸或路径失效）且用户要求模糊时用系统模糊兜底；纯色背景不需要模糊，
    // 其余情况明确关闭，避免上一次打开时开启的强调策略残留。失败（系统不支持 / 无头平台）
    // 只记调试日志
    // 「没有可用背景帧」= 动态背景还没出首帧且没有静态位图与纯色
    const bool solid =
        settings().backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor;
    const bool wantBlur = !solid && d->m_backdropPresenter.frame().isNull() &&
                          d->m_backdropPresenter.staticBackdrop().isNull() &&
                          settings().backgroundBlur > 0;
    if (!win::setWindowBlurBehind(static_cast<quintptr>(winId()), wantBlur) && wantBlur)
    {
        qCDebug(lcLaunchpad) << "window blur unavailable, using solid backdrop";
    }
}

}  // namespace my_dock::ui
