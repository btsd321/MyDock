/**
 * @file   LaunchPadWindowEvents.cpp
 * @brief   LaunchPad 的窗口事件：显示、隐藏、关闭与尺寸变化。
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

void LaunchPadWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    // 每次打开都按光标所在屏幕重新定位：多屏、缩放与任务栏状态都可能已经变化
    updateScreenGeometry();
    updateLayout();

    // 每次打开都从全量索引开始，并把键盘焦点交给窗口；
    // refresh() 内部会重建索引并预热图标（首帧要贴缓存，因此这里不推迟）
    refresh();

    // 壁纸是整屏级的读盘 + 缩放：交给去抖定时器（约 120ms），首帧先显示深色渐变，
    // 避免「窗口还没出来就已经在解码 4K 壁纸」
    scheduleBackgroundRefresh();

    if (windowPresentationEnabled())
    {
        // 窗口必须先真正创建（有 HWND 与 DComp visual）才能挂背景层；
        // 只有绑定成功时 attachWindowBackdrop() 才把宿主切到共享纹理环交付
        attachWindowBackdrop();
    }

    // 动态背景：恢复出帧并开始轮询；上次的最后一帧仍在，入场期间先显示它
    d->m_backdropPresenter.startPlayback();

    // 入场波浪：按 dock 所在边整体滑入，格子按「列」依次起步（同一列的图标同时出现）
    stopSlideAnimation();
    startSlideAnimation(true);

    qCInfo(lcLaunchpad) << "launchpad shown: items" << d->m_filtered.size();
}

void LaunchPadWindow::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // 拖动中被 hide / close / refresh 打断时状态会残留：清掉，避免下次打开还挂着"拿着图标"的样子
    d->m_dragActive = false;
    d->m_dragFrom = -1;
    d->m_dragTarget = -1;
    unsetCursor();
    // 外部拖入的占位与让位动画同样不能跨次残留：下次打开从「没有占位」开始
    resetDropPreview();
    // 下次打开不应该还停在批量编辑态：角标是「当前正在编辑」的信号，隐藏即结束编辑
    if (d->m_batchEditing)
    {
        setBatchEditing(false);
    }
    stopSlideAnimation();
    // 隐藏期间没人看背景：让辅助进程停止出帧，dock 也不再轮询
    d->m_backdropPresenter.pausePlayback();
}

void LaunchPadWindow::closeEvent(QCloseEvent* event)
{
    // 只是隐藏自己：Qt 不把 Qt::Tool 窗口算作「最后一个窗口」，进程不会因此退出；
    // 这里也不主动 quit()，否则 dock 会被一起退掉
    if (d->m_allowClose)
    {
        QWidget::closeEvent(event);
        qCInfo(lcLaunchpad) << "launchpad closed";
        emit closed();
        return;
    }
    if (d->m_slidePhase == SlidePhase::Closing)
    {
        // 退场动画进行中重复 close：等这一遍播完
        event->ignore();
        return;
    }
    if (slideAnimationEnabled() && !d->m_filtered.isEmpty())
    {
        // 先反向播放滑出，动画结束再真正 close（closed() 只发一次）
        event->ignore();
        d->m_allowClose = false;
        startSlideAnimation(false);
        return;
    }
    QWidget::closeEvent(event);
    qCInfo(lcLaunchpad) << "launchpad closed";
    emit closed();
}

void LaunchPadWindow::closeWithoutSlide()
{
    // 启动条目时用：用户点了图标就是要马上看到应用，不再花几百毫秒播退场波浪。
    // 已经收起时直接返回——Qt 的 close() 不看可见性、照样先送 QCloseEvent，
    // 再进来一次会让 closed() 发第二遍
    if (!isVisible())
    {
        return;
    }
    // 先停表复位——退场进行中残留的 Closing 相位会让 closeEvent 忽略这次关闭；
    // 再打开「已放行」标记，让 closeEvent 走真正的关闭分支（closed() 只发一次）
    stopSlideAnimation();
    d->m_allowClose = true;
    close();
    // close() 会同步走完 hideEvent → stopSlideAnimation()，放行标记不会留到下一次打开
}

void LaunchPadWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (d->m_contentOverlay != nullptr)
    {
        d->m_contentOverlay->setGeometry(rect());
    }
    // resizeEvent 内只做纯计算：重算几何 + 请求一次去抖刷新。
    // 读盘解码壁纸、解析 shell 图标都可能耗时几十毫秒，放在这里会让缩放卡顿
    updateLayout();
    scheduleBackgroundRefresh();
}

bool LaunchPadWindow::slideAnimationBlocksInput() const
{
    return d->m_slidePhase != SlidePhase::Idle;
}

}  // namespace my_dock::ui
